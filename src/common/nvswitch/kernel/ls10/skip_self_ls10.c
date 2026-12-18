// SPDX-License-Identifier: MIT
#include "skip_self_ls10.h"

static NvU32
bitCount(NvU32 x)
{
    NvU32 n = 0;
    for (; x; x &= x - 1) ++n;
    return n;
}

static NvBool
validLease(const McLease *l)
{
    NvU32 n;
    if (!l || !l->team || !l->generation || !l->base ||
        l->members >= (1U << MC_GPUS)) return NV_FALSE;
    n = bitCount(l->members);
    return n == 2 || n == 4 || n == 8;
}

int
mcPlanBegin(McPlan *p, const McLease *l)
{
    if (!p || p->dirty || !validLease(l)) return MC_INVALID;
    p->lease = *l;
    p->count = 0;
    p->dirty = NV_FALSE;
    return MC_OK;
}

// One normal, non-extended spray group, one physical egress per member.
// Preserve each peer's (port, VC) pair and put the primary last for LS10.
static int
omit(const McLease *lease, const NvU8 *topo, const McRow *r, McRow *out)
{
    NvU32 i, sender, seen = 0, n = 0, primary = MC_NPORTS;
    NvU32 members = bitCount(lease->members);

    if (r->portNum >= MC_NPORTS || r->index >= 128 ||
        r->entryValid != 1 || r->extendedTable || r->extendedValid ||
        r->numSprayGroups != 1 || r->mcSize != members ||
        r->portsPerSprayGroup[0] != members || r->replicaValid[0] != 1 ||
        r->replicaOffset[0] >= members || r->noDynRsp)
        return MC_INVALID;
    sender = topo[r->portNum];
    if (sender >= MC_GPUS || !(lease->members & (1U << sender)))
        return MC_INVALID;
    *out = *r;
    for (i = 0; i < members; ++i) {
        NvU32 gpu;
        if (r->ports[i] >= MC_NPORTS || r->vcHop[i] > NVSWITCH_MC_VCHOP_FORCE1)
            return MC_INVALID;
        gpu = topo[r->ports[i]];
        if (gpu >= MC_GPUS || (seen & (1U << gpu))) return MC_INVALID;
        seen |= 1U << gpu;
        if (gpu == sender) continue;
        if (i == r->replicaOffset[0]) primary = n;
        out->ports[n] = r->ports[i];
        out->vcHop[n++] = r->vcHop[i];
    }
    if (seen != lease->members || n + 1 != members) return MC_INVALID;
    // If the original primary was local, elect the first remaining peer.
    if (primary == MC_NPORTS) primary = 0;
    {
        NvU32 port = out->ports[primary];
        NvU8 vc = out->vcHop[primary];
        for (i = primary; i + 1 < n; ++i) {
            out->ports[i] = out->ports[i + 1];
            out->vcHop[i] = out->vcHop[i + 1];
        }
        out->ports[n - 1] = port;
        out->vcHop[n - 1] = vc;
    }
    out->ports[n] = out->vcHop[n] = 0;
    out->replicaOffset[0] = n - 1;
    out->mcSize = out->portsPerSprayGroup[0] = n;
    return MC_OK;
}

int
mcPlanAdd(McPlan *p, const McWiring *w, const McObservation *obs)
{
    McChange *c;
    if (!p || !w || !obs || p->dirty || !validLease(&p->lease) ||
        obs->chip >= MC_SWITCHES || obs->target != obs->row.index ||
        obs->address != p->lease.base || p->count >= MC_MAX_ROWS)
        return MC_INVALID;
    c = &p->changes[p->count];
    if (omit(&p->lease, w->gpu[obs->chip], &obs->row, &c->after) != MC_OK)
        return MC_INVALID;
    c->before = *obs;
    ++p->count;
    return MC_OK;
}

int
mcPlanSeal(const McPlan *p, const McWiring *w)
{
    NvU64 seen[MC_SWITCHES] = {0};
    NvU32 count[MC_GPUS] = {0}, chips[MC_GPUS] = {0};
    NvU32 i;
    if (!p || !w || !validLease(&p->lease) ||
        p->count != bitCount(p->lease.members) * MC_LINKS)
        return MC_INVALID;
    for (i = 0; i < p->count; ++i) {
        const McObservation *o = &p->changes[i].before;
        NvU32 sw = o->chip, port = o->row.portNum, g;
        if (sw >= MC_SWITCHES || port >= MC_NPORTS ||
            (seen[sw] & (1ULL << port)) || o->target != p->changes[0].before.target)
            return MC_INVALID;
        g = w->gpu[sw][port];
        if (g >= MC_GPUS || !(p->lease.members & (1U << g))) return MC_INVALID;
        ++count[g];
        chips[g] |= 1U << sw;
        seen[sw] |= 1ULL << port;
    }
    for (i = 0; i < MC_GPUS; ++i)
        if ((p->lease.members & (1U << i)) &&
            (count[i] != MC_LINKS || chips[i] != (1U << MC_SWITCHES) - 1))
            return MC_INVALID;
    return MC_OK;
}

static NvBool
ready(const McBackend *b, const McLease *l)
{
    return b && b->owned && b->matches && b->replace && b->owned(b->ctx, l);
}

// Include even the attempted row: a transport error can follow a successful
// write. Never replay a saved row after losing the group/epoch.
static int
unwind(McPlan *p, const McBackend *b, NvU32 end)
{
    const McLease *l = &p->lease;
    NvBool failed = NV_FALSE;
    while (end) {
        const McChange *c = &p->changes[--end];
        const McObservation *o = &c->before;
        if (!ready(b,l)) return MC_QUARANTINE;
        if (b->matches(b->ctx,l,o,&o->row)) continue;
        if (!b->matches(b->ctx,l,o,&c->after) ||
            !b->replace(b->ctx,l,o,&c->after,&o->row) ||
            !b->matches(b->ctx,l,o,&o->row))
            failed = NV_TRUE;
    }
    if (failed || !ready(b,l)) return MC_QUARANTINE;
    p->dirty = NV_FALSE;
    return MC_OK;
}

int
mcApply(McPlan *p, const McWiring *w, const McBackend *b)
{
    NvU32 i;
    const McLease *l;
    if (!p || p->dirty || mcPlanSeal(p,w) != MC_OK) return MC_INVALID;
    l = &p->lease;
    if (!ready(b,l)) return MC_STALE;
    for (i = 0; i < p->count; ++i) {
        const McObservation *o = &p->changes[i].before;
        if (!b->matches(b->ctx,l,o,&o->row)) return MC_STALE;
    }
    p->dirty = NV_TRUE;
    for (i = 0; i < p->count; ++i) {
        const McChange *c = &p->changes[i];
        const McObservation *o = &c->before;
        if (!ready(b,l) || !b->replace(b->ctx,l,o,&o->row,&c->after) ||
            !b->matches(b->ctx,l,o,&c->after))
            return unwind(p,b,i+1) == MC_OK ? MC_ROLLED_BACK : MC_QUARANTINE;
    }
    return ready(b,l) ? MC_OK : MC_QUARANTINE;
}

int
mcRestore(McPlan *p, const McBackend *b)
{
    if (!p || !p->dirty || !p->count || p->count > MC_MAX_ROWS)
        return MC_INVALID;
    return unwind(p,b,p->count);
}

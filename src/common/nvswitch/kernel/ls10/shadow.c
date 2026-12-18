// SPDX-License-Identifier: MIT
#include "shadow.h"

// Do not use the index in the compacted GET_REMAP response as a slot number.
// Skip unknown layouts. A matching observed remap address is a hypothesis,
// never permission to install or restore any hardware row.
static int
resolve(McShadow *s, const McReader *b, NvU32 sw, NvU32 port, NvU64 base, NvU32 *id)
{
    NVSWITCH_GET_REMAP_POLICY_PARAMS *p = &s->page;
    NvU32 first = 0, i, hits = 0;
    NvU64 used[2] = {0,0};
    while (first < 128) {
        p->tableSelect = NVSWITCH_TABLE_SELECT_REMAP_MULTICAST;
        p->portNum = port;
        p->firstIndex = first;
        p->numEntries = p->nextIndex = 0;
        if (!b->readMap(b->ctx,sw,p) || p->nextIndex <= first || p->nextIndex > 128 ||
            p->numEntries > NVSWITCH_REMAP_POLICY_ENTRIES_MAX ||
            p->numEntries > p->nextIndex - first) return -1;
        for (i = 0; i < p->numEntries; ++i) {
            NVSWITCH_REMAP_POLICY_ENTRY *e = &p->entry[i];
            NvU32 target = e->targetId;
            if (!e->entryValid) continue;
            if (target >= 128 || (used[target/64] & (1ULL << (target%64)))) return -1;
            used[target/64] |= 1ULL << (target%64);
            if (e->address != base) continue;
            if (++hits > 1 || e->flags != NVSWITCH_REMAP_POLICY_FLAGS_REMAP_ADDR ||
                e->addressBase || e->addressLimit || e->addressOffset) return -1;
            *id = target;
        }
        first = p->nextIndex;
    }
    return (int)hits;
}

int
mcScan(McShadow *s, const McWiring *w, McLease l, NvU32 expected, const McReader *b)
{
    NvU32 sw, port, matches = 0, expectedMembers = l.members;
    if (!s || s->plan.dirty || !w || !b || !b->readMap || !b->readRoute ||
        (expected != 2 && expected != 4 && expected != 8) || !l.team || !l.generation || !l.base)
        return MC_INVALID;
    // Infer a candidate set from ingress ports only, never from the RM bitmask.
    // "gpuInstance" and the board's physical NVML indices may differ.
    l.members = 0;
    s->plan.count = 0;
    for (sw = 0; sw < MC_SWITCHES; ++sw) {
        for (port = 0; port < MC_NPORTS; ++port) {
            NvU32 gpu = w->gpu[sw][port], id = 0;
            McObservation *o = &s->obs;
            int n;
            if (gpu == MC_UNWIRED) continue;
            if (gpu >= MC_GPUS) return MC_INVALID;
            n = resolve(s,b,sw,port,l.base,&id);
            if (n < 0) return MC_INVALID;
            if (!n) continue;
            if (matches == MC_MAX_ROWS) return MC_INVALID;
            s->row.portNum = port;
            s->row.index = id;
            s->row.extendedTable = NV_FALSE;
            if (!b->readRoute(b->ctx,sw,&s->row) || s->row.portNum != port ||
                s->row.index != id || !s->row.entryValid) return MC_INVALID;
            o->chip = sw;
            o->target = id;
            o->address = l.base;
            _Static_assert(sizeof(o->row) == sizeof(s->row), "595 MC RID layout");
            __builtin_memcpy(&o->row,&s->row,sizeof(o->row));
            s->plan.changes[matches++].before = *o;
            l.members |= 1U << gpu;
        }
    }
    if (matches != expected * MC_LINKS || (expectedMembers && l.members != expectedMembers) ||
        mcPlanBegin(&s->plan,&l) != MC_OK)
        return MC_INVALID;
    for (sw = 0; sw < matches; ++sw) {
        const McObservation *o = &s->plan.changes[sw].before;
        if (mcPlanAdd(&s->plan,w,o) != MC_OK) return MC_INVALID;
    }
    return mcPlanSeal(&s->plan,w);
}

// Re-resolve every ingress, including ports outside the group. The plan was
// recorded in this same deterministic switch/port order on this descriptor.
int mcCheckRemaps(McShadow *s, const McWiring *w, const McPlan *p, const McReader *b)
{
    NvU32 sw, port, index=0;
    for (sw=0;sw<MC_SWITCHES;++sw) {
        for (port=0;port<MC_NPORTS;++port) {
            NvU32 id=0;
            const McObservation *o;
            int n;
            if (w->gpu[sw][port]==MC_UNWIRED) continue;
            n=resolve(s,b,sw,port,p->lease.base,&id);
            if (n<0) return MC_STALE;
            if (!n) continue;
            if (index>=p->count) return MC_STALE;
            o=&p->changes[index++].before;
            if (o->chip!=sw || o->row.portNum!=port || o->target!=id ||
                o->address!=p->lease.base) return MC_STALE;
        }
    }
    return index==p->count ? MC_OK : MC_STALE;
}

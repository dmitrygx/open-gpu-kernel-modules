// SPDX-License-Identifier: MIT
// Port balancing for one LS10 switch and one source GPU at a time.
// The caller supplies only validated rows of the same, live multicast group.
#include "skip_self_ls10.h"

// Fixed wiring has four or five ingress links per GPU on each switch.
#define MC_INGRESS_LIMIT 5U
#define MC_PAIRS 3U

typedef struct {
    McRow *row;
    NvU8 position[MC_GPUS];
} McIngress;

// Same tile-column pairs as nvswitch_portmap_ls10 (column / 2).
static NvU32
portPair(NvU32 port)
{
    NvU32 p = port % 32;
    if (p < 11) return 0;
    if (p >= 16 && p < 27) return 2;
    return 1;
}

// A round can issue at most one directive per pair. Its most frequent
// pair therefore supplies a lower bound, attained by packRounds().
static NvU32
minRounds(const McRow *row)
{
    NvU32 i, depth = 0, counts[MC_PAIRS] = {0};
    for (i = 0; i < row->mcSize; ++i) {
        NvU32 n = ++counts[portPair(row->ports[i])];
        if (n > depth) depth = n;
    }
    return depth;
}

static NvU32
score(const McIngress *in, NvU32 count)
{
    NvU32 i, peak = 0, total = 0;
    for (i = 0; i < count; ++i) {
        NvU32 d = minRounds(in[i].row);
        if (d > peak) peak = d;
        total += d;
    }
    // A lower peak wins even if the sum of depths increases.
    return peak * (MC_INGRESS_LIMIT * MC_GPUS + 1) + total;
}

static void
swapPorts(McIngress *a, McIngress *b, NvU32 gpu)
{
    NvU32 i = a->position[gpu], j = b->position[gpu];
    NvU32 tmp = a->row->ports[i];
    a->row->ports[i] = b->row->ports[j];
    b->row->ports[j] = tmp;
}

// Keep the total port inventory for each (destination GPU, VC) unchanged.
// Bounded best-improvement search: no recursion or allocation under locks.
static void
balanceLinks(McIngress *in, NvU32 count, NvU32 peers)
{
    NvU32 pass, best = score(in, count);
    for (pass = 0; pass < MC_INGRESS_LIMIT * MC_GPUS; ++pass) {
        NvU32 i, j, g, left = 0, right = 0, dest = MC_GPUS;
        for (i = 0; i < count; ++i) {
            for (j = i + 1; j < count; ++j) {
                for (g = 0; g < MC_GPUS; ++g) {
                    NvU32 x, y, cost;
                    if (!(peers & (1U << g))) continue;
                    x = in[i].position[g];
                    y = in[j].position[g];
                    if (in[i].row->vcHop[x] != in[j].row->vcHop[y] ||
                        portPair(in[i].row->ports[x]) == portPair(in[j].row->ports[y]))
                        continue;
                    swapPorts(&in[i], &in[j], g);
                    cost = score(in, count);
                    swapPorts(&in[i], &in[j], g);
                    if (cost < best) {
                        best = cost;
                        left = i;
                        right = j;
                        dest = g;
                    }
                }
            }
        }
        if (dest == MC_GPUS) break;
        swapPorts(&in[left], &in[right], dest);
    }
}

// Put occurrence k of each pair in round k. Reserve the last slot of the
// last round for the primary replica, preserving its GPU and its VC.
static void
packRounds(McRow *row)
{
    NvU32 depth = minRounds(row), i, j, n = row->mcSize, pos = 0;
    NvU8 indices[MC_GPUS][MC_PAIRS], used[MC_GPUS] = {0}, next[MC_PAIRS] = {0};
    NvU32 ports[MC_GPUS];
    NvU8 vc[MC_GPUS];
    for (i = 0; i < n; ++i) {
        NvU32 pair = portPair(row->ports[i]);
        NvU32 round = i + 1 == n ? depth - 1 : next[pair]++;
        indices[round][used[round]++] = (NvU8)i;
        ports[i] = row->ports[i];
        vc[i] = row->vcHop[i];
    }
    for (i = 0; i < depth; ++i) {
        for (j = 0; j < used[i]; ++j) {
            NvU32 src = indices[i][j];
            row->ports[pos] = ports[src];
            row->vcHop[pos++] = vc[src];
        }
    }
}

int
mcBalancePorts(McPlan *plan, const McWiring *wiring)
{
    NvU32 sw, sender;
    if (!plan || plan->dirty || !wiring || mcPlanSeal(plan, wiring) != MC_OK)
        return MC_INVALID;
    for (sw = 0; sw < MC_SWITCHES; ++sw) {
        const NvU8 *topo = wiring->gpu[sw];
        for (sender = 0; sender < MC_GPUS; ++sender) {
            McIngress in[MC_INGRESS_LIMIT];
            NvU32 peers = plan->lease.members & ~(1U << sender);
            NvU32 i, n = 0;
            if (!(plan->lease.members & (1U << sender))) continue;
            for (i = 0; i < plan->count; ++i) {
                McChange *c = &plan->changes[i];
                McRow *row = &c->after;
                NvU32 j, seen = 0;
                if (c->before.chip != sw || topo[c->before.row.portNum] != sender)
                    continue;
                if (n >= MC_INGRESS_LIMIT || !row->mcSize || row->mcSize >= MC_GPUS ||
                    !row->replicaValid[0] || row->replicaOffset[0] != row->mcSize - 1)
                    return MC_INVALID;
                in[n].row = row;
                for (j = 0; j < row->mcSize; ++j) {
                    NvU32 gpu;
                    if (row->ports[j] >= MC_NPORTS) return MC_INVALID;
                    gpu = topo[row->ports[j]];
                    if (gpu >= MC_GPUS || (seen & (1U << gpu))) return MC_INVALID;
                    seen |= 1U << gpu;
                    in[n].position[gpu] = (NvU8)j;
                }
                if (seen != peers) return MC_INVALID;
                ++n;
            }
            if (!n) return MC_INVALID;
            balanceLinks(in, n, peers);
            for (i = 0; i < n; ++i) packRounds(in[i].row);
        }
    }
    return MC_OK;
}

// SPDX-License-Identifier: MIT
// Internal LS10 pilot. No ioctl, user-provided slot, or global mode.
#ifndef MC_CTRL_EXCLUDE_SELF_LS10_H
#define MC_CTRL_EXCLUDE_SELF_LS10_H
#include "ctrl_dev_nvswitch.h"

#define MC_LINKS 18U
#define MC_SWITCHES 4U
#define MC_GPUS 8U
#define MC_NPORTS 64U
#define MC_MAX_ROWS (MC_GPUS * MC_LINKS)
#define MC_UNWIRED 0xffU

typedef NVSWITCH_SET_MC_RID_TABLE_PARAMS McRow;

// The adapter supplies a pinned allocation, not an address guessed from a
// snapshot. Peer numbers are normalized against the trusted board topology.
typedef struct {
    NvU64 team, generation, base;
    NvU32 members;
} McLease;

typedef struct {
    NvU8 gpu[MC_SWITCHES][MC_NPORTS];
} McWiring;

typedef struct {
    NvU32 chip;
    NvU32 target;
    NvU64 address;
    McRow row;
} McObservation;

typedef struct {
    McObservation before;
    McRow after;
} McChange;

typedef struct {
    McLease lease;
    NvU32 count;
    NvBool dirty;
    McChange changes[MC_MAX_ROWS];
} McPlan;

// All callbacks run under the same exclusive allocation guard. A backend
// must reject a stale generation, even for an identical row at the same MCID.
typedef struct {
    void *ctx;
    NvBool (*owned)(void *, const McLease *);
    NvBool (*matches)(void *, const McLease *, const McObservation *, const McRow *);
    NvBool (*replace)(void *, const McLease *, const McObservation *, const McRow *, const McRow *);
} McBackend;

enum McResult {
    MC_OK = 0, MC_INVALID, MC_STALE, MC_ROLLED_BACK, MC_QUARANTINE
};

// Start with a zero-initialized plan. Do not reuse a dirty plan.
int mcPlanBegin(McPlan *, const McLease *);
int mcPlanAdd(McPlan *, const McWiring *, const McObservation *);
int mcPlanSeal(const McPlan *, const McWiring *);
int mcBalancePorts(McPlan *, const McWiring *);
int mcApply(McPlan *, const McWiring *, const McBackend *);
int mcRestore(McPlan *, const McBackend *);
#endif

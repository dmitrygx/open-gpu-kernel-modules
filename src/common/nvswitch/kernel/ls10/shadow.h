// SPDX-License-Identifier: MIT
#ifndef MC_CTRL_SHADOW_H
#define MC_CTRL_SHADOW_H
#include "skip_self_ls10.h"

// Linux supplies the device-level locking. The two callbacks may only READ.
// The same scanner is run on the lab captures and in the diagnostic build.
typedef struct {
    void *ctx;
    NvBool (*readMap)(void *, NvU32, NVSWITCH_GET_REMAP_POLICY_PARAMS *);
    NvBool (*readRoute)(void *, NvU32, NVSWITCH_GET_MC_RID_TABLE_PARAMS *);
} McReader;

typedef struct {
    McPlan plan;
    NVSWITCH_GET_REMAP_POLICY_PARAMS page;
    NVSWITCH_GET_MC_RID_TABLE_PARAMS row;
    McObservation obs;
} McShadow;

int mcScan(McShadow *, const McWiring *, McLease, NvU32, const McReader *);
int mcCheckRemaps(McShadow *, const McWiring *, const McPlan *, const McReader *);
#endif

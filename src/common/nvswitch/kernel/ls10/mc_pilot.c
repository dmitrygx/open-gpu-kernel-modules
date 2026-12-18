// SPDX-License-Identifier: MIT
// Dedicated single-node LS10 pilot. The caller pins the RM export, the original
// MCFLA descriptor, GPU locks, the driver lock and all four switch locks.
#include "nvlink_export.h"
#include "common_nvswitch.h"
#include "ls10/ls10.h"
#include "shadow.h"
#include "lab_wiring.h"
#include "mc_abi.h"
extern NvlStatus nvswitch_ctrl_get_remap_policy_ls10(nvswitch_device *, NVSWITCH_GET_REMAP_POLICY_PARAMS *);
typedef struct {
    nvswitch_device **devs;
    McShadow shadow;
    McLease pinned;
    McRow scratch;
} McOp;

typedef struct {
    McPlan plan; // Always original -> current, even after several mode changes.
    NvU32 flags;
} McActive;

static NvBool readMap(void *ctx,NvU32 sw,NVSWITCH_GET_REMAP_POLICY_PARAMS *p)
{
    McOp *op=ctx;
    return nvswitch_ctrl_get_remap_policy_ls10(op->devs[sw],p)==NVL_SUCCESS;
}
static NvBool readRoute(void *ctx,NvU32 sw,NVSWITCH_GET_MC_RID_TABLE_PARAMS *p)
{
    McOp *op=ctx;
    return nvswitch_ctrl_get_mc_rid_table_ls10(op->devs[sw],p)==NVL_SUCCESS;
}
static NvBool pinned(void *ctx,const McLease *l)
{
    const McLease *p=&((McOp*)ctx)->pinned;
    return l->team==p->team && l->generation==p->generation && l->base==p->base && l->members==p->members;
}
static NvBool sameRow(const NVSWITCH_GET_MC_RID_TABLE_PARAMS *r,const McRow *e)
{
    NvU32 i;
    if (r->portNum!=e->portNum || r->index!=e->index || !r->entryValid ||
        r->extendedTable || r->extendedValid || r->noDynRsp || r->numSprayGroups!=1 ||
        r->mcSize!=e->mcSize || r->mcSize>MC_GPUS ||
        r->portsPerSprayGroup[0]!=e->portsPerSprayGroup[0] ||
        r->replicaValid[0]!=e->replicaValid[0] ||
        r->replicaOffset[0]!=e->replicaOffset[0]) return NV_FALSE;
    for (i=0;i<e->mcSize;++i)
        if (r->ports[i]!=e->ports[i] || r->vcHop[i]!=e->vcHop[i]) return NV_FALSE;
    return NV_TRUE;
}
static NvBool matches(void *ctx,const McLease *l,const McObservation *o,const McRow *e)
{
    McOp *op=ctx;
    NVSWITCH_GET_MC_RID_TABLE_PARAMS *r=&op->shadow.row;
    if (!pinned(ctx,l) || o->chip>=4 || e->index!=o->target || e->portNum!=o->row.portNum)
        return NV_FALSE;
    __builtin_memset(r,0,sizeof(*r));
    r->portNum=e->portNum;
    r->index=o->target;
    return readRoute(ctx,o->chip,r) && sameRow(r,e);
}
static NvBool replace(void *ctx,const McLease *l,const McObservation *o,const McRow *a,const McRow *b)
{
    McOp *op=ctx;
    if (!matches(ctx,l,o,a) || b->index!=a->index || b->portNum!=a->portNum) return NV_FALSE;
    op->scratch=*b;
    return nvswitch_ctrl_set_mc_rid_table_ls10(op->devs[o->chip],&op->scratch)==NVL_SUCCESS;
}
NvU32 nvswitch_lib_mc_pilot(nvswitch_device **devs,NvU64 team,NvU64 generation,NvU64 base,
                              NvU32 members,NvU32 count,McCtrlRequest *req,void **state)
{
    McOp *op;
    McActive *active=*state, *save=NULL;
    McPlan *prior=active ? &active->plan : NULL, *plan;
    NvU32 flags;
    McReader reader={0,readMap,readRoute};
    McBackend backend={0,pinned,matches,replace};
    NvU32 i,result=MC_CTRL_STATUS_INVALID_ROUTES;
    int ret;
    if (!mcCtrlValidRequest(req)) return MC_CTRL_STATUS_BAD_REQUEST;
    if (req->abi==MC_CTRL_ABI_V3) {
        flags=req->op;
        if (flags & MC_CTRL_UPDATE_BALANCE_ONLY) {
            if (!active) return MC_CTRL_STATUS_BAD_REQUEST;
            flags=MC_CTRL_FLAG_EXCLUDE_SELF | (flags & MC_CTRL_FLAG_BALANCE_PORTS);
        }
    } else {
        flags=req->op==MC_CTRL_OP_ENABLE_EXCLUDE_SELF ?
              (active ? active->flags : MC_CTRL_FLAG_EXCLUDE_SELF) : 0;
    }
    for (i=0;i<4;i++) {
        nvswitch_device *dev=devs[i];
        if (!dev || !NVSWITCH_IS_DEVICE_INITIALIZED(dev) ||
            !nvswitch_is_ls10_device_id(dev->nvlink_device->pciInfo.pciDeviceId)) return MC_CTRL_STATUS_UNSUPPORTED_TOPOLOGY;
    }
    op=nvswitch_os_malloc(sizeof(*op));
    if (!op) return MC_CTRL_STATUS_BUSY;
    nvswitch_os_memset(op,0,sizeof(*op));
    op->devs=devs;
    op->pinned=(McLease){team,generation,base,members};
    backend.ctx=reader.ctx=op;
    plan=&op->shadow.plan;
    if (prior) {
        result=MC_CTRL_STATUS_STALE_MAPPING;
        if (!pinned(op,&prior->lease) || !prior->dirty ||
            mcPlanSeal(prior,&labWiring)!=MC_OK ||
            mcCheckRemaps(&op->shadow,&labWiring,prior,&reader)!=MC_OK)
            goto done;
        if (req->abi==MC_CTRL_ABI_V1) { result=MC_CTRL_STATUS_ALREADY_ACTIVE; goto done; }
        req->rows=prior->count;
        for (i=0;i<prior->count;++i) {
            const McChange *c=&prior->changes[i];
            if (!matches(op,&prior->lease,&c->before,&c->after)) goto done;
        }
        if (flags==active->flags) { result=MC_CTRL_STATUS_OK; goto done; }

        // Derive every destination from the original routes. Never balance
        // an already transformed plan or lose the original restore points.
        result=MC_CTRL_STATUS_INVALID_ROUTES;
        if (mcPlanBegin(plan,&prior->lease)!=MC_OK) goto done;
        for (i=0;i<prior->count;++i) {
            const McObservation *orig=&prior->changes[i].before;
            if (flags) {
                if (mcPlanAdd(plan,&labWiring,orig)!=MC_OK) goto done;
            } else {
                plan->changes[i].before=*orig;
                plan->changes[i].after=orig->row;
                ++plan->count;
            }
        }
    } else {
        if (mcScan(&op->shadow,&labWiring,op->pinned,count,&reader)!=MC_OK) goto done;
        req->rows=plan->count;
        if (!flags) { result=MC_CTRL_STATUS_OK; goto done; }
    }
    if ((flags & MC_CTRL_FLAG_BALANCE_PORTS) && mcBalancePorts(plan,&labWiring)!=MC_OK)
        goto done;
    if (flags) {
        save=nvswitch_os_malloc(sizeof(*save));
        if (!save) { result=MC_CTRL_STATUS_BUSY; goto done; }
        save->plan=*plan;
        save->flags=flags;
    }
    // Roll back a failed transition to the immediately preceding mode.
    // Publish the new descriptor state only after the last verified write.
    if (prior) {
        for (i=0;i<prior->count;++i)
            plan->changes[i].before.row=prior->changes[i].after;
    }
    ret=mcApply(plan,&labWiring,&backend);
    if (ret==MC_OK) {
        if (save) save->plan.dirty=NV_TRUE;
        *state=save;
        save=NULL;
        if (active) nvswitch_os_free(active);
        result=MC_CTRL_STATUS_OK;
    } else {
        result=ret==MC_QUARANTINE ? MC_CTRL_STATUS_RECOVERY_REQUIRED :
               ret==MC_ROLLED_BACK ? MC_CTRL_STATUS_ROLLED_BACK : MC_CTRL_STATUS_STALE_MAPPING;
    }
done:
    if (save) nvswitch_os_free(save);
    nvswitch_os_free(op);
    return result;
}

// SPDX-License-Identifier: MIT
#ifndef MC_CTRL_ABI_H
#define MC_CTRL_ABI_H

/* Experimental driver ABI. Only the exported group FD selects the target. */
#define MC_CTRL_NR 0x7dU
#define MC_CTRL_ABI_V1 0x594d4301U
#define MC_CTRL_OP_PROBE 0U
#define MC_CTRL_OP_ENABLE_EXCLUDE_SELF 1U
#define MC_CTRL_ABI_V2 0x594d4302U
#define MC_CTRL_OP_DISABLE_EXCLUDE_SELF 2U

// V3 op replaces the full configuration unless UPDATE_BALANCE_ONLY is set.
#define MC_CTRL_ABI_V3 0x594d4303U
#define MC_CTRL_FLAG_EXCLUDE_SELF 0x01U
#define MC_CTRL_FLAG_BALANCE_PORTS 0x02U
#define MC_CTRL_UPDATE_BALANCE_ONLY 0x100U

enum McCtrlStatus {
    MC_CTRL_STATUS_OK = 0,
    MC_CTRL_STATUS_BAD_REQUEST = 1,
    MC_CTRL_STATUS_INVALID_FD = 2,
    MC_CTRL_STATUS_WRONG_OBJECT = 3,
    MC_CTRL_STATUS_NOT_OWNER = 4,
    MC_CTRL_STATUS_INVALID_GROUP = 5,
    MC_CTRL_STATUS_UNSUPPORTED_TOPOLOGY = 6,
    MC_CTRL_STATUS_BUSY = 7,
    MC_CTRL_STATUS_DISABLED = 8,
    MC_CTRL_STATUS_STALE_MAPPING = 9,
    MC_CTRL_STATUS_INVALID_ROUTES = 10,
    MC_CTRL_STATUS_ROLLED_BACK = 11,
    MC_CTRL_STATUS_RECOVERY_REQUIRED = 12,
    MC_CTRL_STATUS_ALREADY_ACTIVE = 13,
    MC_CTRL_STATUS_NOT_BOUND = 14,
    MC_CTRL_STATUS_UNSUPPORTED = 15,
    MC_CTRL_STATUS_CUDA = 16,
};

typedef struct {
    unsigned int abi, op, status, rows;
} McCtrlRequest;

static inline int mcCtrlValidRequest(const McCtrlRequest *r)
{
    switch (r->abi) {
    case MC_CTRL_ABI_V1:
        return r->op == MC_CTRL_OP_PROBE || r->op == MC_CTRL_OP_ENABLE_EXCLUDE_SELF;
    case MC_CTRL_ABI_V2:
        return r->op == MC_CTRL_OP_ENABLE_EXCLUDE_SELF || r->op == MC_CTRL_OP_DISABLE_EXCLUDE_SELF;
    case MC_CTRL_ABI_V3:
        return r->op == 0 || r->op == MC_CTRL_FLAG_EXCLUDE_SELF ||
               r->op == (MC_CTRL_FLAG_EXCLUDE_SELF | MC_CTRL_FLAG_BALANCE_PORTS) ||
               r->op == MC_CTRL_UPDATE_BALANCE_ONLY ||
               r->op == (MC_CTRL_UPDATE_BALANCE_ONLY | MC_CTRL_FLAG_BALANCE_PORTS);
    default:
        return 0;
    }
}
#endif

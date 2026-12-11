#include "gt_abi.h"

#include "gt_x64.h"

static const GtAbi k_win64 = {
    GT_ABI_WIN64,
    "win64",
    {GT_RCX, GT_RDX, GT_R8, GT_R9, -1, -1},
    4,
    32,
    {GT_RBX, GT_R12, GT_R13, GT_R14, GT_R15, GT_RSI, GT_RDI, -1},
    7,
    16,
};

static const GtAbi k_sysv64 = {
    GT_ABI_SYSV64,
    "sysv64",
    {GT_RDI, GT_RSI, GT_RDX, GT_RCX, GT_R8, GT_R9},
    6,
    0,
    {GT_RBX, GT_R12, GT_R13, GT_R14, GT_R15, -1, -1, -1},
    5,
    16,
};

const GtAbi *gt_abi_win64(void) {
    return &k_win64;
}

const GtAbi *gt_abi_sysv64(void) {
    return &k_sysv64;
}

const GtAbi *gt_abi_for_target(const char *target_id) {
    if (target_id && strstr(target_id, "linux")) return &k_sysv64;
    return &k_win64;
}

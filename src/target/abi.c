#include "gt_abi.h"

static const GtAbi k_win64 = {
    GT_ABI_WIN64,
    "win64",
    {GT_RCX, GT_RDX, GT_R8, GT_R9, -1, -1},
    4,
    32,
    {GT_RBX, GT_R12, GT_R13, GT_R14, GT_R15, GT_RSI, GT_RDI, -1},
    7,
    16,
    64,
    false,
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
    64,
    false,
};

/* i686：EAX/ECX/EDX 为易失寄存器（cdecl 返回值用 EAX），保留列表取 EBX/ESI/EDI */
static const GtAbi k_win32 = {
    GT_ABI_WIN32,
    "win32",
    {-1, -1, -1, -1, -1, -1},
    0,
    0,
    {GT_RBX, GT_RSI, GT_RDI, -1, -1, -1, -1, -1},
    3,
    16,
    32,
    true,
};

static const GtAbi k_sysv32 = {
    GT_ABI_SYSV32,
    "sysv32",
    {-1, -1, -1, -1, -1, -1},
    0,
    0,
    {GT_RBX, GT_RSI, GT_RDI, -1, -1, -1, -1, -1},
    3,
    16,
    32,
    true,
};

const GtAbi *gt_abi_win64(void) {
    return &k_win64;
}

const GtAbi *gt_abi_sysv64(void) {
    return &k_sysv64;
}

const GtAbi *gt_abi_win32(void) {
    return &k_win32;
}

const GtAbi *gt_abi_sysv32(void) {
    return &k_sysv32;
}

const GtAbi *gt_abi_for_target(const char *target_id) {
    if (!target_id) return &k_win64;
    /* 裸机目标（*-none）：无 OS，按 SysV 整数调用约定传递参数 */
    if (strstr(target_id, "-none")) {
        return strstr(target_id, "i686") ? &k_sysv32 : &k_sysv64;
    }
    if (strstr(target_id, "i686") || strstr(target_id, "win32")) {
        if (strstr(target_id, "linux")) return &k_sysv32;
        return &k_win32;
    }
    if (strstr(target_id, "linux")) return &k_sysv64;
    return &k_win64;
}

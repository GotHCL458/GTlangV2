#ifndef GT_ABI_H
#define GT_ABI_H

#include "gt_common.h"

typedef enum GtAbiKind {
    GT_ABI_WIN64 = 0,
    GT_ABI_SYSV64 = 1,
    GT_ABI_WIN32 = 2,  /* i686-win32：cdecl / stdcall（整型参数全部走栈） */
    GT_ABI_SYSV32 = 3  /* i686-linux：SysV i386（整型参数全部走栈，返回值 EAX） */
} GtAbiKind;

typedef struct GtAbi {
    GtAbiKind kind;
    const char *name;
    int arg_regs[6];
    int n_arg_regs;
    int shadow_space;     /* Win64 = 32，其余 = 0 */
    int callee_saved[8];  /* 不含 rbp/rsp */
    int n_callee_saved;
    int stack_align;      /* 16 */
    int bits;             /* 32 / 64 */
    bool stack_args;      /* true：整型参数从右到左压栈（cdecl） */
} GtAbi;

const GtAbi *gt_abi_win64(void);
const GtAbi *gt_abi_sysv64(void);
const GtAbi *gt_abi_win32(void);
const GtAbi *gt_abi_sysv32(void);
const GtAbi *gt_abi_for_target(const char *target_id); /* "x86_64-win64" / "i686-linux" 等 */

#endif /* GT_ABI_H */

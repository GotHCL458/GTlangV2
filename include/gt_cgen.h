#ifndef GT_CGEN_H
#define GT_CGEN_H

#include "gt_common.h"

struct GtFunc;

/* 把 LIR 函数翻译为可移植 C 源码（含 C 运行时）。
 * bits 为目标位宽（决定运行时 __gt_write 的参数宽度）。 */
char *gt_cgen_source(const struct GtFunc *const *funcs, uint32_t nfuncs, uint8_t bits);
void gt_cgen_free(char *src);

#endif /* GT_CGEN_H */

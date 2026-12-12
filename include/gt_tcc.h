#ifndef GT_TCC_H
#define GT_TCC_H

#include "gt_common.h"

/* 内嵌 TCC（四目标各一份）是否可用（构建时生成 blob） */
bool gt_tcc_backend_available(void);

/* 用内嵌 TCC 把 C 源码编译为目标文件；成功返回对象文件路径（堆字符串，调用方
 * 负责删除文件与 free），失败返回 NULL 并写 err。target_id 见 gtc targets。 */
char *gt_tcc_compile_obj(const char *c_src, const char *target_id, char *err, size_t errcap);

#endif /* GT_TCC_H */

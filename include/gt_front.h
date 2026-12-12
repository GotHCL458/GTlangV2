#ifndef GT_FRONT_H
#define GT_FRONT_H

#include "gt_common.h"

/* GTLang 前端（子集）：UTF-8 源码 → 词法/语法/类型检查 → LIR。
 * 当前支持：fn/const/import、i64/bool/void、变量与赋值、if/elif/else、
 * while/loop/for..、break/continue、return、调用、算术/比较/逻辑/位运算、三元。
 * 尚未支持：字符串/浮点/结构体/枚举/trait/match/闭包/泛型/借用等（给出 E00x 诊断）。 */

/* 只做词法/语法/类型检查；返回错误个数（0 表示通过） */
int gt_front_check_source(const char *name, const char *src);

/* 展开用户模块 import（递归读入 a/b/c.gt 或 a/b/c/mod.gt 源码并拼接）；
 * 成功返回 malloc 的合并源码（调用方 free），失败返回 NULL。 */
char *gt_front_expand_imports(const char *name, const char *src, int *errors);

/* 编译为可执行文件；成功返回 0，失败返回 -1（诊断已输出，err 里是概要） */
int gt_front_build_source(const char *name, const char *src, const char *target_id, const char *out_path,
                          char *err, size_t errcap);

/* 内部：把源码降级为 LIR 函数数组（供单测）；失败返回 NULL */
typedef struct GtFunc GtFunc;
GtFunc **gt_front_lower_source(const char *name, const char *src, uint32_t *out_n, int *errors);

/* 字符串字面量表：由 gt_front_lower_source 填充，随下一次 lower 重置。
 * data 不以 NUL 结尾，len 为字节数（编译期会补 NUL 写入 .rdata）。 */
typedef struct GtStrLit {
    const char *name;
    const char *data;
    uint32_t len;
} GtStrLit;

uint32_t gt_front_string_count(void);
const GtStrLit *gt_front_string_at(uint32_t i);

/* 本次 lower 是否使用了浮点类型（32 位目标暂不支持，build 阶段报错） */
bool gt_front_used_floats(void);

/* 标记本次降级是否为裸机目标（*-none）：开启 outb/inb/cli/sti/hlt 内建。
 * 必须在 gt_front_lower_source / gt_front_build_source 之前调用。 */
void gt_front_set_bare(bool on);

#endif /* GT_FRONT_H */

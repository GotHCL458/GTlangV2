#ifndef GT_ENCODING_H
#define GT_ENCODING_H

#include "gt_common.h"

#include <stdio.h>

/* 终端多编码自适配：内部统一 UTF-8，输出前按目标终端编码转换。
 * 目标编码来源优先级：GT_OUTPUT_ENCODING 环境变量 > 平台探测（控制台代码页 / locale）。 */
void gt_out_init(void);
const char *gt_out_encoding_name(void);

/* 显式转换（测试/工具）：target = utf8 | gbk | ansi | ascii */
size_t gt_out_convert(const char *target, const char *utf8, char *out, size_t cap);

/* 按当前目标编码写出 */
size_t gt_out_encode(const char *utf8, char *out, size_t cap);
void gt_out_write(FILE *f, const char *utf8);
void gt_out_byte(FILE *f, int c);
void gt_fprintf(FILE *f, const char *fmt, ...);
void gt_printf(const char *fmt, ...);

/* 在包含本头文件前定义 GT_IO_ADAPT，可让本文件里的 printf/fprintf/fputs/fputc 自动走编码适配 */
#ifdef GT_IO_ADAPT
#define fprintf gt_fprintf
#define fputs(s, f) gt_out_write((f), (s))
#define fputc(c, f) gt_out_byte((f), (c))
#define printf gt_printf
#endif

#endif /* GT_ENCODING_H */

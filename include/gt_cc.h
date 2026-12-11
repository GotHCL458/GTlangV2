#ifndef GT_CC_H
#define GT_CC_H

#include <stdbool.h>
#include <stddef.h>

/* 内嵌改版 TCC 的封装：仅用于 C 源码编译（cblock/运行时/互操作调试） */
bool gt_cc_available(void);
const char *gt_cc_version(void);

/* 返回值：0 成功；-1 失败（errbuf 内含错误文本） */
int gt_cc_compile(const char *c_source, const char *out_path, char *errbuf, size_t errcap);

/* 只编译为目标文件（GTLang 的 cblock/运行时走此路径，由自带链接器负责链接） */
int gt_cc_compile_object(const char *c_source, const char *out_path, char *errbuf, size_t errcap);

/* 在内存中编译并立即执行 C 源码（用于自检与冒烟测试）；返回进程退出码，失败返回 -1 */
int gt_cc_run_string(const char *c_source, char *errbuf, size_t errcap);

#endif /* GT_CC_H */

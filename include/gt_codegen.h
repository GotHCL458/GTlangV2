#ifndef GT_CODEGEN_H
#define GT_CODEGEN_H

#include "gt_abi.h"
#include "gt_obj.h"

/* 内建最小运行时（不再有自研编码器）：
 * 运行时桩以 NASM 源文本书写，构建期经内嵌 NASM 发行版汇编为目标格式对象
 * （win64/win32/elf64/elf32），再并入 gtc 的链接输入。 */
void gt_rt_add_exit(GtObject *obj, const GtAbi *abi);

/* 入口桩：PE 生成 __gt_start（调用 entry 后 ExitProcess）；ELF 生成 _start（调用 entry 后 exit）。 */
void gt_rt_add_start(GtObject *obj, const GtAbi *abi, const char *entry);

/* 底层输出：__gt_write(ptr, len)；Windows 走 GetStdHandle/WriteFile，Linux 走 write 系统调用。 */
void gt_rt_add_write(GtObject *obj, const GtAbi *abi);

/* 裸机目标（x86_64-none / i686-none）：一次性并入
 *   _start（32 位带 Multiboot v1 头）、串口版 __gt_write、__gt_exit（cli/hlt），
 *   以及端口 IO 与 CPU 控制内建 __gt_outb/__gt_inb/__gt_cli/__gt_sti/__gt_hlt。 */
void gt_rt_add_bare(GtObject *obj, int bits);

#endif /* GT_CODEGEN_H */

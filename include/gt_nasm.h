#ifndef GT_NASM_H
#define GT_NASM_H

#include "gt_common.h"

/* ---------------- 内嵌 NASM 发行版 ----------------
 * 构建期把宿主平台的 NASM 官方发行版可执行文件以 base64 编码内嵌（见 tools/gen_nasm_blob.*），
 * 运行期首次使用时解码落盘到临时目录并执行：
 *     平铺机器码：nasm -f bin      （asm 源首行自动加 `bits 32|64`）
 *     目标对象  ：nasm -f <fmt>    （win64 / win32 / elf64 / elf32，供运行时桩使用）
 * 同一个发行版二进制按 `bits` 指令产出 32/64 位机器码，即“双端（Windows/Linux）多架构”。
 * 内嵌不可用时汇编直接失败（不再回退自研汇编器）。 */

extern const char gt_nasm_b64[];     /* 生成于 build/nasm_blob.c */
extern const size_t gt_nasm_b64_len; /* base64 字符数，0 表示未内嵌 */

/* 汇编为平铺机器码（-f bin）：成功返回 true 并给出 malloc 的缓冲（调用方 free）。
 * bits 取 32 或 64。失败返回 false 并写入 NASM 的诊断（含行号）。 */
bool gt_nasm_assemble(const char *src, int bits, uint8_t **out, uint32_t *out_len, char *err, size_t errcap);

/* 汇编为指定格式的目标文件（fmt 取 "win64"/"win32"/"elf64"/"elf32"），
 * 返回 malloc 的临时文件路径（调用方负责 remove + free）；失败返回 NULL。 */
char *gt_nasm_assemble_to_file(const char *src, const char *fmt, char *err, size_t errcap);

/* 内嵌 nasm 是否可用（必要时触发一次落盘）；不可用时 err 给出原因。 */
bool gt_nasm_embedded_ready(char *err, size_t errcap);

/* 内嵌 nasm 落盘后的路径；不可用返回 NULL。 */
const char *gt_nasm_embedded_path(void);

/* 内嵌 nasm 版本串（执行 `nasm -v` 的首行，形如 "NASM version 3.02 ..."）；
 * 未内嵌或执行失败返回 false。 */
bool gt_nasm_embedded_version(char *out, size_t cap);

/* 删除落盘的临时文件（进程退出时自动调用，可重复调用）。 */
void gt_nasm_cleanup(void);

#endif /* GT_NASM_H */

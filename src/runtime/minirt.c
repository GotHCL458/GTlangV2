#include "gt_codegen.h"

#include "gt_x64.h"

/* 内建最小运行时：__gt_exit(code)
 * Win64：走 kernel32!ExitProcess 导入（IAT 间接调用）
 * SysV64：exit(60) 系统调用 */
void gt_rt_add_exit(GtObject *obj, const GtAbi *abi) {
    GtBuf *b;
    uint32_t off;
    const uint32_t sec = 0; /* codegen_build 的首段是 .text */

    if (!obj || !abi || obj->nsections == 0) return;
    b = gt_buf_new();

    if (abi->kind == GT_ABI_WIN64) {
        GtMem rip;
        rip.base = -1;
        rip.index = -1;
        rip.scale = 1;
        rip.disp = 0;
        rip.rip = true;
        gt_x64_alu_ri(b, GT_X64_MODE_64, GT_ALU_SUB, GT_RSP, 0x28); /* 影子空间 + 对齐 */
        gt_x64_call_mem(b, GT_X64_MODE_64, &rip);
        gt_buf_u8(b, 0x0F);
        gt_buf_u8(b, 0x0B); /* ud2 */
        off = gt_obj_reserve(obj, sec, (uint32_t)b->len);
        gt_obj_write_bytes(obj, sec, off, b->data, (uint32_t)b->len);
        gt_obj_add_reloc(obj, sec, off + (uint32_t)b->len - 6, GT_RELOC_REL32, "__imp_ExitProcess", 0);
        if (!gt_obj_find_symbol(obj, "__imp_ExitProcess")) {
            gt_obj_add_symbol(obj, "__imp_ExitProcess", GT_SYM_IMPORT, 0, 0, "kernel32.dll");
        }
    } else {
        gt_x64_mov_rr(b, GT_X64_MODE_32, GT_RAX, GT_RDI); /* mov eax, edi */
        gt_x64_mov_ri(b, GT_X64_MODE_32, GT_RAX, 60);     /* exit */
        gt_x64_syscall(b);
        gt_buf_u8(b, 0x0F);
        gt_buf_u8(b, 0x0B);
        off = gt_obj_reserve(obj, sec, (uint32_t)b->len);
        gt_obj_write_bytes(obj, sec, off, b->data, (uint32_t)b->len);
    }
    gt_obj_add_symbol(obj, "__gt_exit", GT_SYM_GLOBAL, sec, off, NULL);
    gt_buf_free(b);
}

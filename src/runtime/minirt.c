#include "gt_codegen.h"

#include "gt_x64.h"

/* 内建最小运行时：__gt_exit(code)
 * Win64：走 kernel32!ExitProcess 导入（IAT 间接调用）
 * SysV64：exit(60) 系统调用
 * Win32：push 参数后 call dword ptr [__imp_ExitProcess]（绝对地址重定位）
 * SysV32：exit(1) 走 int 0x80 */
void gt_rt_add_exit(GtObject *obj, const GtAbi *abi) {
    GtBuf *b;
    uint32_t off;
    const uint32_t sec = 0; /* codegen_build 的首段是 .text */

    if (!obj || !abi || obj->nsections == 0) return;
    b = gt_buf_new();

    if (abi->bits == 32) {
        if (abi->kind == GT_ABI_WIN32) {
            GtMem arg;
            GtMem abs;
            arg.base = GT_RSP;
            arg.index = -1;
            arg.scale = 1;
            arg.disp = 4;
            arg.rip = false;
            gt_x64_push_mem(b, GT_X64_MODE_32, &arg);
            abs.base = -1;
            abs.index = -1;
            abs.scale = 1;
            abs.disp = 0;
            abs.rip = false;
            gt_x64_call_mem(b, GT_X64_MODE_32, &abs);
            gt_buf_u8(b, 0x0F);
            gt_buf_u8(b, 0x0B); /* ud2 */
            off = gt_obj_reserve(obj, sec, (uint32_t)b->len);
            gt_obj_write_bytes(obj, sec, off, b->data, (uint32_t)b->len);
            gt_obj_add_reloc(obj, sec, off + (uint32_t)b->len - 6, GT_RELOC_ABS32, "__imp_ExitProcess", 0);
            if (!gt_obj_find_symbol(obj, "__imp_ExitProcess")) {
                gt_obj_add_symbol(obj, "__imp_ExitProcess", GT_SYM_IMPORT, 0, 0, "kernel32.dll");
            }
        } else {
            GtMem arg;
            arg.base = GT_RSP;
            arg.index = -1;
            arg.scale = 1;
            arg.disp = 4;
            arg.rip = false;
            gt_x64_mov_r_m(b, GT_X64_MODE_32, GT_RAX, &arg, 8); /* mov eax, [esp+4] */
            gt_x64_mov_rr(b, GT_X64_MODE_32, GT_RBX, GT_RAX);   /* mov ebx, eax */
            gt_x64_mov_ri(b, GT_X64_MODE_32, GT_RAX, 1);        /* exit */
            gt_x64_int80(b);
            gt_buf_u8(b, 0x0F);
            gt_buf_u8(b, 0x0B);
            off = gt_obj_reserve(obj, sec, (uint32_t)b->len);
            gt_obj_write_bytes(obj, sec, off, b->data, (uint32_t)b->len);
        }
    } else if (abi->kind == GT_ABI_WIN64) {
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

/* PE：__gt_start 调用 main，并把返回值作为进程退出码 */
void gt_rt_add_start(GtObject *obj, const GtAbi *abi, const char *entry) {
    GtBuf *b;
    uint32_t off, entry_rel_off;

    if (!obj || !abi || !entry) return;
    if (abi->kind != GT_ABI_WIN64 && abi->kind != GT_ABI_WIN32) return; /* ELF 由 _start 处理 */
    b = gt_buf_new();

    if (abi->bits == 64) {
        GtMem rip;
        rip.base = -1;
        rip.index = -1;
        rip.scale = 1;
        rip.disp = 0;
        rip.rip = true;
        gt_x64_alu_ri(b, GT_X64_MODE_64, GT_ALU_SUB, GT_RSP, 0x28); /* 影子空间 + 对齐（7 字节） */
        gt_x64_call_rel32(b, 0);                                  /* 5 字节：E8 + rel32 */
        entry_rel_off = (uint32_t)b->len - 4;
        gt_x64_mov_rr(b, GT_X64_MODE_32, GT_RCX, GT_RAX); /* mov ecx, eax */
        gt_x64_call_mem(b, GT_X64_MODE_64, &rip);
        gt_buf_u8(b, 0x0F);
        gt_buf_u8(b, 0x0B); /* ud2 */
        off = gt_obj_reserve(obj, (uint32_t)0, (uint32_t)b->len);
        gt_obj_write_bytes(obj, 0, off, b->data, (uint32_t)b->len);
        gt_obj_add_reloc(obj, 0, off + entry_rel_off, GT_RELOC_REL32, entry, 0);
        gt_obj_add_reloc(obj, 0, off + (uint32_t)b->len - 6, GT_RELOC_REL32, "__imp_ExitProcess", 0);
    } else {
        GtMem abs;
        abs.base = -1;
        abs.index = -1;
        abs.scale = 1;
        abs.disp = 0;
        abs.rip = false;
        gt_x64_call_rel32(b, 0); /* call main */
        entry_rel_off = (uint32_t)b->len - 4;
        gt_x64_push(b, GT_X64_MODE_32, GT_RAX); /* push eax（ExitProcess 参数） */
        gt_x64_call_mem(b, GT_X64_MODE_32, &abs);
        gt_buf_u8(b, 0x0F);
        gt_buf_u8(b, 0x0B);
        off = gt_obj_reserve(obj, (uint32_t)0, (uint32_t)b->len);
        gt_obj_write_bytes(obj, 0, off, b->data, (uint32_t)b->len);
        gt_obj_add_reloc(obj, 0, off + entry_rel_off, GT_RELOC_REL32, entry, 0);
        gt_obj_add_reloc(obj, 0, off + (uint32_t)b->len - 6, GT_RELOC_ABS32, "__imp_ExitProcess", 0);
    }
    if (!gt_obj_find_symbol(obj, "__imp_ExitProcess")) {
        gt_obj_add_symbol(obj, "__imp_ExitProcess", GT_SYM_IMPORT, 0, 0, "kernel32.dll");
    }
    gt_obj_add_symbol(obj, "__gt_start", GT_SYM_GLOBAL, 0, off, NULL);
    gt_buf_free(b);
}

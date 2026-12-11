#include "gt_obj.h"

#include "gt_x64.h"

/* B2 冒烟程序：直接用编码器生成 Win64 代码，经自有 COFF/PE 链接器产出 hello.exe。
 * 覆盖：Win64 ABI 栈对齐、间接调用（导入表 IAT）、RIP 相对数据引用、重定位回填。 */
int gt_demo_hello_pe(const char *out_path, char *err, size_t errcap) {
    GtObject *o = gt_obj_new();
    GtBuf *b = gt_buf_new();
    const GtX64Mode M = GT_X64_MODE_64;
    const char *msg = "hello, gt world!\n";
    uint32_t msglen = (uint32_t)strlen(msg);
    GtMem rip;
    GtMem stack_arg;
    uint32_t text, data, rdata;
    int rc;

    rip.base = -1;
    rip.index = -1;
    rip.scale = 1;
    rip.disp = 0;
    rip.rip = true;

    stack_arg.base = GT_RSP;
    stack_arg.index = -1;
    stack_arg.scale = 1;
    stack_arg.disp = 0x20; /* 第 5 个参数：lpOverlapped（影子空间之上） */
    stack_arg.rip = false;

    text = gt_obj_add_section(o, ".text", GT_SEC_TEXT, 16);
    data = gt_obj_add_section(o, ".data", GT_SEC_DATA, 8);
    rdata = gt_obj_add_section(o, ".rdata", GT_SEC_RDONLY, 8);

    /* sub rsp, 0x28 : 影子空间 32 + 保持 16B 对齐 */
    gt_x64_alu_ri(b, M, GT_ALU_SUB, GT_RSP, 0x28);

    /* GetStdHandle(STD_OUTPUT_HANDLE = -11) */
    gt_x64_mov_ri(b, M, GT_RCX, (uint64_t)(int64_t)-11);
    gt_x64_call_mem(b, M, &rip);
    gt_obj_add_reloc(o, text, (uint32_t)b->len - 4, GT_RELOC_REL32, "__imp_GetStdHandle", 0);

    /* WriteFile(handle, msg, len, &written, NULL) */
    gt_x64_mov_rr(b, M, GT_RCX, GT_RAX);
    gt_x64_lea(b, M, GT_RDX, &rip);
    gt_obj_add_reloc(o, text, (uint32_t)b->len - 4, GT_RELOC_REL32, "msg", 0);
    gt_x64_mov_ri(b, M, GT_R8, msglen);
    gt_x64_lea(b, M, GT_R9, &rip);
    gt_obj_add_reloc(o, text, (uint32_t)b->len - 4, GT_RELOC_REL32, "written", 0);
    gt_x64_mov_m_imm32(b, M, &stack_arg, 0, 8);
    gt_x64_call_mem(b, M, &rip);
    gt_obj_add_reloc(o, text, (uint32_t)b->len - 4, GT_RELOC_REL32, "__imp_WriteFile", 0);

    /* ExitProcess(0) */
    gt_x64_alu_rr(b, GT_X64_MODE_32, GT_ALU_XOR, GT_RCX, GT_RCX);
    gt_x64_call_mem(b, M, &rip);
    gt_obj_add_reloc(o, text, (uint32_t)b->len - 4, GT_RELOC_REL32, "__imp_ExitProcess", 0);

    /* add rsp, 0x28; ret（不可达，保持结构完整） */
    gt_x64_alu_ri(b, M, GT_ALU_ADD, GT_RSP, 0x28);
    gt_x64_ret(b);

    {
        uint32_t code_off = gt_obj_reserve(o, text, (uint32_t)b->len);
        gt_obj_write_bytes(o, text, code_off, b->data, (uint32_t)b->len);
    }
    {
        uint32_t data_off = gt_obj_reserve(o, rdata, msglen);
        gt_obj_write_bytes(o, rdata, data_off, msg, msglen);
    }
    (void)gt_obj_reserve(o, data, 4); /* DWORD written */

    gt_obj_add_symbol(o, "mainCRTStartup", GT_SYM_GLOBAL, text, 0, NULL);
    gt_obj_add_symbol(o, "msg", GT_SYM_LOCAL, rdata, 0, NULL);
    gt_obj_add_symbol(o, "written", GT_SYM_LOCAL, data, 0, NULL);
    gt_obj_add_symbol(o, "__imp_GetStdHandle", GT_SYM_IMPORT, 0, 0, "kernel32.dll");
    gt_obj_add_symbol(o, "__imp_WriteFile", GT_SYM_IMPORT, 0, 0, "kernel32.dll");
    gt_obj_add_symbol(o, "__imp_ExitProcess", GT_SYM_IMPORT, 0, 0, "kernel32.dll");

    rc = gt_pe_link(o, out_path, "mainCRTStartup", err, errcap);
    gt_buf_free(b);
    gt_obj_free(o);
    return rc;
}

#include "gt_cc.h"
#include "gt_codegen.h"
#include "gt_common.h"
#include "gt_encoding.h"
#include "gt_ir.h"
#include "gt_obj.h"
#include "gt_platform.h"
#include "gt_x64.h"

static int g_pass = 0;
static int g_fail = 0;

#define CHECK(cond)                                                                       \
    do {                                                                                  \
        if (cond) {                                                                       \
            g_pass++;                                                                     \
        } else {                                                                          \
            g_fail++;                                                                     \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                        \
        }                                                                                 \
    } while (0)

static void hex_of(const GtBuf *b, char *out, size_t cap) {
    size_t i;
    out[0] = '\0';
    for (i = 0; i < b->len && strlen(out) + 4 < cap; i++) {
        char t[8];
        snprintf(t, sizeof(t), i ? " %02x" : "%02x", b->data[i]);
        strncat(out, t, cap - strlen(out) - 1);
    }
}

static void expect_hex(const GtBuf *b, const char *expect) {
    char got[512];
    hex_of(b, got, sizeof(got));
    if (strcmp(got, expect) != 0) {
        printf("FAIL hex: got [%s] expect [%s]\n", got, expect);
        g_fail++;
    } else {
        g_pass++;
    }
}

static void expect_text(const GtBuf *b, GtX64Mode m, const char *expect) {
    char text[256];
    size_t used = gt_x64_disasm(b->data, b->len, m, text, sizeof(text));
    if (used != b->len || strcmp(text, expect) != 0) {
        printf("FAIL text: got [%s] (used=%u/%u) expect [%s]\n", text, (unsigned)used, (unsigned)b->len, expect);
        g_fail++;
    } else {
        g_pass++;
    }
}

static void test_encode_roundtrip(void) {
    GtBuf *b = gt_buf_new();
    GtMem mem;

    gt_x64_mov_rr(b, GT_X64_MODE_64, GT_RAX, GT_RBX);
    expect_hex(b, "48 89 d8");
    expect_text(b, GT_X64_MODE_64, "mov rax, rbx");
    gt_buf_reset(b);

    gt_x64_mov_rr(b, GT_X64_MODE_64, GT_R8, GT_R9);
    expect_hex(b, "4d 89 c8");
    expect_text(b, GT_X64_MODE_64, "mov r8, r9");
    gt_buf_reset(b);

    /* 非对称高寄存器：校验 REX.R/B 归属（89 的 reg 是源、rm 是目的） */
    gt_x64_mov_rr(b, GT_X64_MODE_64, GT_RBX, GT_R10);
    expect_hex(b, "4c 89 d3");
    expect_text(b, GT_X64_MODE_64, "mov rbx, r10");
    gt_buf_reset(b);

    gt_x64_alu_rr(b, GT_X64_MODE_64, GT_ALU_ADD, GT_R10, GT_RBX);
    expect_hex(b, "49 01 da");
    expect_text(b, GT_X64_MODE_64, "add r10, rbx");
    gt_buf_reset(b);

    gt_x64_mov_ri(b, GT_X64_MODE_64, GT_RAX, 0x1122334455667788ull);
    expect_hex(b, "48 b8 88 77 66 55 44 33 22 11");
    expect_text(b, GT_X64_MODE_64, "mov rax, 0x1122334455667788");
    gt_buf_reset(b);

    gt_x64_mov_ri(b, GT_X64_MODE_32, GT_RAX, 0x1234);
    expect_hex(b, "b8 34 12 00 00");
    expect_text(b, GT_X64_MODE_32, "mov eax, 0x1234");
    gt_buf_reset(b);

    gt_x64_alu_rr(b, GT_X64_MODE_64, GT_ALU_ADD, GT_RAX, GT_RCX);
    expect_hex(b, "48 01 c8");
    expect_text(b, GT_X64_MODE_64, "add rax, rcx");
    gt_buf_reset(b);

    gt_x64_alu_rr(b, GT_X64_MODE_64, GT_ALU_SUB, GT_RDX, GT_RSI);
    expect_hex(b, "48 29 f2");
    expect_text(b, GT_X64_MODE_64, "sub rdx, rsi");
    gt_buf_reset(b);

    gt_x64_alu_ri(b, GT_X64_MODE_64, GT_ALU_CMP, GT_RAX, 8);
    expect_hex(b, "48 81 f8 08 00 00 00");
    expect_text(b, GT_X64_MODE_64, "cmp rax, 0x8");
    gt_buf_reset(b);

    gt_x64_test_rr(b, GT_X64_MODE_64, GT_RAX, GT_RAX);
    expect_hex(b, "48 85 c0");
    expect_text(b, GT_X64_MODE_64, "test rax, rax");
    gt_buf_reset(b);

    gt_x64_test_ri(b, GT_X64_MODE_64, GT_RAX, 0x10);
    expect_hex(b, "48 f7 c0 10 00 00 00");
    expect_text(b, GT_X64_MODE_64, "test rax, 0x10");
    gt_buf_reset(b);

    mem.base = GT_RBX;
    mem.index = -1;
    mem.scale = 1;
    mem.disp = 8;
    mem.rip = false;
    gt_x64_lea(b, GT_X64_MODE_64, GT_RAX, &mem);
    expect_hex(b, "48 8d 43 08");
    expect_text(b, GT_X64_MODE_64, "lea rax, [rbx+0x8]");
    gt_buf_reset(b);

    mem.base = GT_RBP;
    mem.disp = 0;
    gt_x64_mov_r_m(b, GT_X64_MODE_64, GT_RAX, &mem, 8);
    expect_hex(b, "48 8b 45 00");
    expect_text(b, GT_X64_MODE_64, "mov rax, [rbp]");
    gt_buf_reset(b);

    mem.base = GT_R12;
    mem.index = GT_R13;
    mem.scale = 4;
    mem.disp = 0x10;
    gt_x64_mov_r_m(b, GT_X64_MODE_64, GT_RAX, &mem, 8);
    expect_hex(b, "4b 8b 44 ac 10");
    expect_text(b, GT_X64_MODE_64, "mov rax, [r12+r13*4+0x10]");
    gt_buf_reset(b);

    gt_x64_shift_imm(b, GT_X64_MODE_64, GT_SHIFT_SHL, GT_RAX, 3);
    expect_hex(b, "48 c1 e0 03");
    expect_text(b, GT_X64_MODE_64, "shl rax, 0x3");
    gt_buf_reset(b);

    gt_x64_shift_cl(b, GT_X64_MODE_64, GT_SHIFT_SHR, GT_RBX);
    expect_hex(b, "48 d3 eb");
    expect_text(b, GT_X64_MODE_64, "shr rbx, cl");
    gt_buf_reset(b);

    gt_x64_imul_rr(b, GT_X64_MODE_64, GT_RAX, GT_RBX);
    expect_hex(b, "48 0f af c3");
    expect_text(b, GT_X64_MODE_64, "imul rax, rbx");
    gt_buf_reset(b);

    gt_x64_imul_ri(b, GT_X64_MODE_64, GT_RAX, GT_RBX, 7);
    expect_hex(b, "48 69 c3 07 00 00 00");
    expect_text(b, GT_X64_MODE_64, "imul rax, rbx, 0x7");
    gt_buf_reset(b);

    gt_x64_idiv(b, GT_X64_MODE_64, GT_RCX);
    expect_hex(b, "48 f7 f9");
    expect_text(b, GT_X64_MODE_64, "idiv rcx");
    gt_buf_reset(b);

    gt_x64_cqo(b, GT_X64_MODE_64);
    expect_hex(b, "48 99");
    expect_text(b, GT_X64_MODE_64, "cqo");
    gt_buf_reset(b);

    gt_x64_setcc(b, GT_CC_NE, GT_RAX);
    expect_hex(b, "0f 95 c0");
    expect_text(b, GT_X64_MODE_64, "setne al");
    gt_buf_reset(b);

    gt_x64_cmovcc(b, GT_X64_MODE_64, GT_CC_G, GT_RAX, GT_RBX);
    expect_hex(b, "48 0f 4f c3");
    expect_text(b, GT_X64_MODE_64, "cmovg rax, rbx");
    gt_buf_reset(b);

    gt_x64_movzx(b, GT_X64_MODE_64, GT_RAX, GT_RBX, 1);
    expect_hex(b, "48 0f b6 c3");
    expect_text(b, GT_X64_MODE_64, "movzx rax, bl");
    gt_buf_reset(b);

    gt_x64_jmp_rel32(b, 0x10);
    expect_hex(b, "e9 10 00 00 00");
    expect_text(b, GT_X64_MODE_64, "jmp +0x10");
    gt_buf_reset(b);

    gt_x64_jcc_rel32(b, GT_CC_NE, -0x20);
    expect_hex(b, "0f 85 e0 ff ff ff");
    expect_text(b, GT_X64_MODE_64, "jne -0x20");
    gt_buf_reset(b);

    gt_x64_call_rel32(b, 0x40);
    expect_hex(b, "e8 40 00 00 00");
    expect_text(b, GT_X64_MODE_64, "call +0x40");
    gt_buf_reset(b);

    gt_x64_push(b, GT_X64_MODE_64, GT_R12);
    expect_hex(b, "41 54");
    expect_text(b, GT_X64_MODE_64, "push r12");
    gt_buf_reset(b);

    gt_x64_pop(b, GT_X64_MODE_64, GT_RBX);
    expect_hex(b, "5b");
    expect_text(b, GT_X64_MODE_64, "pop rbx");
    gt_buf_reset(b);

    gt_x64_ret(b);
    expect_hex(b, "c3");
    expect_text(b, GT_X64_MODE_64, "ret");
    gt_buf_reset(b);

    gt_x64_ret_imm(b, 4);
    expect_hex(b, "c2 04 00");
    expect_text(b, GT_X64_MODE_64, "ret 0x4");
    gt_buf_reset(b);

    gt_x64_syscall(b);
    expect_hex(b, "0f 05");
    expect_text(b, GT_X64_MODE_64, "syscall");
    gt_buf_reset(b);

    gt_x64_nop(b);
    expect_hex(b, "90");
    expect_text(b, GT_X64_MODE_64, "nop");
    gt_buf_reset(b);

    /* 32 位模式 */
    gt_x64_mov_rr(b, GT_X64_MODE_32, GT_RAX, GT_RBX);
    expect_hex(b, "89 d8");
    expect_text(b, GT_X64_MODE_32, "mov eax, ebx");
    gt_buf_reset(b);

    gt_x64_push(b, GT_X64_MODE_32, GT_RAX);
    expect_hex(b, "50");
    expect_text(b, GT_X64_MODE_32, "push eax");
    gt_buf_reset(b);

    gt_buf_free(b);
}

static GtFunc *build_valid_func(void) {
    GtFunc *f = gt_func_new("demo", 64);
    GtOperand ops[4];
    uint32_t bb0, bb1;

    bb0 = gt_block_new(f);
    bb1 = gt_block_new(f);

    ops[0] = gt_op_vreg(0, 8);
    ops[1] = gt_op_imm(1, 8);
    gt_inst_new(f, bb0, GT_OP_MOV, ops, 2);

    ops[0] = gt_op_imm(GT_CC_NE, 8);
    ops[1] = gt_op_label(bb1);
    gt_inst_new(f, bb0, GT_OP_JCC, ops, 2);

    gt_inst_new(f, bb1, GT_OP_SAFEPOINT, NULL, 0);
    ops[0] = gt_op_vreg(1, 8);
    gt_inst_new(f, bb1, GT_OP_CALL, ops, 1);
    gt_inst_new(f, bb1, GT_OP_RET, NULL, 0);

    f->frame_size = 16;
    f->nparams = 0;
    f->vreg_count = 2;
    return f;
}

static void expect_verify(const GtFunc *f, GtVerifyCode want) {
    GtVerifyError err;
    bool ok = gt_ir_verify(f, &err);
    if (!ok && err.code != want) {
        printf("FAIL verify: got %s want %s (%s)\n", gt_verify_code_name(err.code), gt_verify_code_name(want), err.msg);
        g_fail++;
        return;
    }
    if (ok && want != GT_VERIFY_OK) {
        printf("FAIL verify: passed, want %s\n", gt_verify_code_name(want));
        g_fail++;
        return;
    }
    g_pass++;
}

static void test_ir_verify(void) {
    GtFunc *f;
    GtVerifyError err;

    f = build_valid_func();
    expect_verify(f, GT_VERIFY_OK);
    CHECK(gt_ir_verify(f, &err));
    gt_func_free(f);

    /* 使用前未定义 */
    f = gt_func_new("use_before_def", 64);
    {
        uint32_t bb = gt_block_new(f);
        GtOperand ops[2];
        ops[0] = gt_op_vreg(1, 8);
        ops[1] = gt_op_vreg(0, 8);
        gt_inst_new(f, bb, GT_OP_ADD, ops, 2);
        gt_inst_new(f, bb, GT_OP_RET, NULL, 0);
        f->frame_size = 16;
        f->nparams = 0;
    }
    expect_verify(f, GT_VERIFY_USE_BEFORE_DEF);
    gt_func_free(f);

    /* 缺少终结指令 */
    f = gt_func_new("no_term", 64);
    {
        uint32_t bb = gt_block_new(f);
        GtOperand ops[2];
        ops[0] = gt_op_vreg(0, 8);
        ops[1] = gt_op_imm(1, 8);
        gt_inst_new(f, bb, GT_OP_MOV, ops, 2);
        f->frame_size = 16;
    }
    expect_verify(f, GT_VERIFY_NO_TERMINATOR);
    gt_func_free(f);

    /* 终结指令后还有指令 */
    f = gt_func_new("after_term", 64);
    {
        uint32_t bb = gt_block_new(f);
        gt_inst_new(f, bb, GT_OP_RET, NULL, 0);
        gt_inst_new(f, bb, GT_OP_NOP, NULL, 0);
        f->frame_size = 16;
    }
    expect_verify(f, GT_VERIFY_INST_AFTER_TERMINATOR);
    gt_func_free(f);

    /* 标签越界 */
    f = gt_func_new("bad_label", 64);
    {
        uint32_t bb = gt_block_new(f);
        GtOperand ops[1];
        ops[0] = gt_op_label(9);
        gt_inst_new(f, bb, GT_OP_JMP, ops, 1);
        f->frame_size = 16;
    }
    expect_verify(f, GT_VERIFY_BAD_LABEL);
    gt_func_free(f);

    /* call 前缺 safepoint */
    f = gt_func_new("call_no_sp", 64);
    {
        uint32_t bb = gt_block_new(f);
        GtOperand ops[1];
        ops[0] = gt_op_sym("puts", 8);
        gt_inst_new(f, bb, GT_OP_CALL, ops, 1);
        gt_inst_new(f, bb, GT_OP_RET, NULL, 0);
        f->frame_size = 16;
    }
    expect_verify(f, GT_VERIFY_CALL_WITHOUT_SAFEPOINT);
    gt_func_free(f);

    /* 栈帧未对齐 */
    f = gt_func_new("bad_frame", 64);
    {
        uint32_t bb = gt_block_new(f);
        gt_inst_new(f, bb, GT_OP_RET, NULL, 0);
        f->frame_size = 8;
    }
    expect_verify(f, GT_VERIFY_FRAME_UNALIGNED);
    gt_func_free(f);
}

static void test_ir_dump(void) {
    GtFunc *f = build_valid_func();
    FILE *tmp = tmpfile();
    char buf[1024];
    size_t n;
    CHECK(tmp != NULL);
    if (tmp) {
        gt_ir_dump(f, tmp);
        fflush(tmp);
        fseek(tmp, 0, SEEK_SET);
        n = fread(buf, 1, sizeof(buf) - 1, tmp);
        buf[n] = '\0';
        CHECK(strstr(buf, "func demo") != NULL);
        CHECK(strstr(buf, "(bits=64") != NULL);
        CHECK(strstr(buf, "jcc") != NULL);
        fclose(tmp);
    }
    gt_func_free(f);
}

static void test_stubs(void) {
    uint32_t n = 0, i, j;
    const GtStub *stubs = gt_stub_table(&n);
    GtBuf *b;

    CHECK(n >= 6);
    CHECK(stubs != NULL);
    for (i = 0; i < n; i++) {
        CHECK(stubs[i].name != NULL);
        CHECK(stubs[i].len > 0);
        CHECK(stubs[i].bytes != NULL);
        for (j = i + 1; j < n; j++) CHECK(strcmp(stubs[i].name, stubs[j].name) != 0);
    }

    b = gt_buf_new();
    gt_x64_alu_rr(b, GT_X64_MODE_32, GT_ALU_XOR, GT_RAX, GT_RAX);
    gt_x64_ret(b);
    for (i = 0; i < n; i++) {
        if (strcmp(stubs[i].name, "common.ret0") == 0) {
            CHECK(stubs[i].len == b->len);
            CHECK(memcmp(stubs[i].bytes, b->data, b->len) == 0);
        }
    }
    gt_buf_free(b);

    for (i = 0; i < n; i++) {
        if (strcmp(stubs[i].name, "linux.syscall_ret") == 0) {
            char text[64];
            size_t used = gt_x64_disasm(stubs[i].bytes, stubs[i].len, GT_X64_MODE_64, text, sizeof(text));
            CHECK(used > 0);
            CHECK(strcmp(text, "syscall") == 0);
        }
        if (strcmp(stubs[i].name, "linux.exit0") == 0) {
            char text[64];
            size_t used = gt_x64_disasm(stubs[i].bytes, stubs[i].len, GT_X64_MODE_64, text, sizeof(text));
            CHECK(used > 0);
            CHECK(strcmp(text, "xor edi, edi") == 0);
        }
    }
}

static void test_platform(void) {
    const GtPlatform *pf = gt_platform();
    FILE *tmp;
    char buf[4096];
    size_t n;

    CHECK(pf != NULL);
    CHECK(strstr(gt_platform_version_line(), "gtc 0.1.0-dev") != NULL);

    tmp = tmpfile();
    CHECK(tmp != NULL);
    if (!tmp) return;
    gt_platform_print_help(tmp);
    fflush(tmp);
    fseek(tmp, 0, SEEK_SET);
    n = fread(buf, 1, sizeof(buf) - 1, tmp);
    buf[n] = '\0';
    fclose(tmp);

    if (pf->kind == GT_PLATFORM_WINDOWS) {
        CHECK(strstr(buf, "PE32+") != NULL);
        CHECK(strstr(buf, "kernel32.dll") != NULL);
        CHECK(strstr(buf, "link.exe") != NULL);
        CHECK(strstr(buf, "ELF64") == NULL);
        CHECK(strstr(buf, "not a dynamic executable") == NULL);
    } else {
        CHECK(strstr(buf, "ELF64") != NULL);
        CHECK(strstr(buf, "syscall") != NULL);
        CHECK(strstr(buf, "not a dynamic executable") != NULL);
        CHECK(strstr(buf, "kernel32.dll") == NULL);
    }

    tmp = tmpfile();
    if (tmp) {
        gt_platform_print_targets(tmp);
        fflush(tmp);
        fseek(tmp, 0, SEEK_SET);
        n = fread(buf, 1, sizeof(buf) - 1, tmp);
        buf[n] = '\0';
        fclose(tmp);
        CHECK(strstr(buf, "x86_64-win64") != NULL);
        CHECK(strstr(buf, "x86_64-linux") != NULL);
        CHECK(strstr(buf, "x86_64-none") != NULL);
        CHECK(strstr(buf, "i686-win32") != NULL);
        CHECK(strstr(buf, "i686-linux") != NULL);
        CHECK(strstr(buf, "i686-none") != NULL);
    }
}

static void test_embedded_cc(void) {
    char err[4096];
    const char *obj = "gt_probe_test.o";
    FILE *f;
    long sz = -1;
    if (!gt_cc_available()) {
        printf("note: embedded tcc unavailable in this build\n");
        return;
    }
    CHECK(strstr(gt_cc_version(), "TinyCC") != NULL);
    err[0] = '\0';
    if (gt_cc_compile_object("int gt_probe(void){ return 42; }\n", obj, err, sizeof(err)) != 0) {
        printf("tcc object compile failed: %s\n", err);
        CHECK(0);
        return;
    }
    f = fopen(obj, "rb");
    CHECK(f != NULL);
    if (f) {
        fseek(f, 0, SEEK_END);
        sz = ftell(f);
        fclose(f);
    }
    CHECK(sz > 0);
    remove(obj);
}

static void test_pe_build(void) {
    const char *p = "gt_hello_pe_test.exe";
    char err[512];
    FILE *f;
    uint8_t h[0x100];
    size_t n = 0;
    uint32_t e_lfanew = 0;

    err[0] = '\0';
    if (gt_demo_hello_pe(p, err, sizeof(err)) != 0) {
        printf("pe build failed: %s\n", err);
        CHECK(0);
        return;
    }
    f = fopen(p, "rb");
    CHECK(f != NULL);
    if (!f) return;
    n = fread(h, 1, sizeof(h), f);
    fclose(f);
    CHECK(n >= 0x90);
    CHECK(h[0] == 'M' && h[1] == 'Z');
    e_lfanew = (uint32_t)h[0x3C] | ((uint32_t)h[0x3D] << 8) | ((uint32_t)h[0x3E] << 16) | ((uint32_t)h[0x3F] << 24);
    CHECK(e_lfanew == 0x80);
    CHECK(h[0x80] == 'P' && h[0x81] == 'E');
    CHECK(h[0x98] == 0x0B && h[0x99] == 0x02); /* PE32+ magic */
    remove(p);
}

static GtFunc *build_add_func(void) {
    GtFunc *f = gt_func_new("add2", 64);
    uint32_t bb = gt_block_new(f);
    GtOperand ops[4];
    ops[0] = gt_op_vreg(0, 8);
    ops[1] = gt_op_imm(40, 8);
    gt_inst_new(f, bb, GT_OP_MOV, ops, 2);
    ops[0] = gt_op_vreg(1, 8);
    ops[1] = gt_op_imm(2, 8);
    gt_inst_new(f, bb, GT_OP_MOV, ops, 2);
    ops[0] = gt_op_vreg(2, 8);
    ops[1] = gt_op_vreg(0, 8);
    ops[2] = gt_op_vreg(1, 8);
    gt_inst_new(f, bb, GT_OP_ADD, ops, 3);
    gt_inst_new(f, bb, GT_OP_RET, NULL, 0);
    f->vreg_count = 3;
    return f;
}

static void test_regalloc_and_isel(void) {
    GtFunc *f = build_add_func();
    GtRegPlan plan;
    GtObject *o;
    char err[512];
    const GtFunc *list[1];
    const GtAbi *abi = gt_abi_win64();

    gt_regalloc_plan(f, abi, &plan);
    CHECK(plan.nvregs >= 3);
    CHECK(plan.frame_size % 16u == 0);
    CHECK(plan.frame_size >= 32);
    CHECK(plan.nspill + (plan.nvregs - plan.nspill) == plan.nvregs);
    CHECK(plan.nsaves <= (uint32_t)abi->n_callee_saved);

    list[0] = f;
    err[0] = '\0';
    o = gt_codegen_build(list, 1, abi, err, sizeof(err));
    CHECK(o != NULL);
    if (!o) {
        printf("codegen failed: %s\n", err);
        gt_regalloc_free(&plan);
        gt_func_free(f);
        return;
    }
    CHECK(o->nsections >= 1);
    CHECK(o->sections[0].buf->len > 0);
    {
        const GtSymbol *s = gt_obj_find_symbol(o, "add2");
        CHECK(s != NULL);
        if (s) {
            CHECK(s->kind == GT_SYM_GLOBAL);
            CHECK(s->section == 0);
            CHECK(s->offset == 0);
        }
    }
    gt_obj_free(o);
    gt_regalloc_free(&plan);
    gt_func_free(f);
}

static void test_isel_targets(void) {
    const char *pe = "gt_isel_test.exe";
    const char *elf = "gt_isel_test.elf";
    char err[512];
    FILE *f;
    uint8_t h[0x100];
    size_t n;
    int rc;

    err[0] = '\0';
    rc = gt_demo_isel("x86_64-win64", pe, err, sizeof(err));
    if (rc != 0) {
        printf("isel pe failed: %s\n", err);
        CHECK(0);
    } else {
        CHECK(1);
        f = fopen(pe, "rb");
        CHECK(f != NULL);
        if (f) {
            n = fread(h, 1, sizeof(h), f);
            fclose(f);
            CHECK(n >= 0x90);
            CHECK(h[0] == 'M' && h[1] == 'Z');
            CHECK(h[0x80] == 'P' && h[0x81] == 'E');
        }
        remove(pe);
    }

    err[0] = '\0';
    rc = gt_demo_isel("x86_64-linux", elf, err, sizeof(err));
    if (rc != 0) {
        printf("isel elf failed: %s\n", err);
        CHECK(0);
    } else {
        CHECK(1);
        f = fopen(elf, "rb");
        CHECK(f != NULL);
        if (f) {
            n = fread(h, 1, sizeof(h), f);
            fclose(f);
            CHECK(n >= 64);
            CHECK(h[0] == 0x7F && h[1] == 'E' && h[2] == 'L' && h[3] == 'F');
            CHECK(h[4] == 2);                             /* ELFCLASS64 */
            CHECK(h[16] == 2 && h[17] == 0);              /* ET_EXEC */
            CHECK(h[18] == 0x3E && h[19] == 0);           /* EM_X86_64 */
        }
        remove(elf);
    }
}

static void test_encoding(void) {
    char buf[64];
    size_t n;

    n = gt_out_convert("utf8", "中文", buf, sizeof(buf));
    CHECK(n == 6);
    CHECK(memcmp(buf, "中文", 6) == 0);

    n = gt_out_convert("ascii", "a中b", buf, sizeof(buf));
    CHECK(n == 3);
    CHECK(strcmp(buf, "a?b") == 0);

    n = gt_out_convert("gbk", "中", buf, sizeof(buf));
    CHECK(n == 2);
    {
        unsigned char b0 = (unsigned char)buf[0];
        unsigned char b1 = (unsigned char)buf[1];
        CHECK(b0 == 0xD6 && b1 == 0xD0);
    }

    gt_out_init();
    CHECK(gt_out_encoding_name() != NULL);
}

int main(void) {
    test_encode_roundtrip();
    test_ir_verify();
    test_ir_dump();
    test_stubs();
    test_platform();
    test_encoding();
    test_embedded_cc();
    test_pe_build();
    test_regalloc_and_isel();
    test_isel_targets();
    printf("\nunit tests: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}

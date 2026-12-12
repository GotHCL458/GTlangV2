#include "gt_codegen.h"

#include "gt_x64.h"

/* 字符串 / 整数输出运行时：
 *   __gt_write(buf, len)  写 stdout
 *   __gt_puts(ptr)        NUL 结尾字符串
 *   __gt_puti(v)          十进制整数
 * 入口约定按目标 ABI：SysV64(RDI/RSI)、Win64(RCX/RDX)、i386 cdecl(栈)。 */

typedef struct RtFix {
    uint32_t off;
    uint32_t label;
} RtFix;

typedef struct RtRel {
    uint32_t off;
    uint8_t kind;
    char sym[48];
} RtRel;

typedef struct Rt {
    GtBuf *b;
    GtX64Mode mode;
    GtAbiKind kind;
    int bits;
    uint32_t labels[512];
    uint32_t nlabels;
    RtFix fixes[1024];
    uint32_t nfix;
    RtRel rels[64];
    uint32_t nrel;
} Rt;

#define M64 GT_X64_MODE_64
#define M32 GT_X64_MODE_32

static GtMem mm(int base, int32_t disp) {
    GtMem m;
    m.base = base;
    m.index = -1;
    m.scale = 1;
    m.disp = disp;
    m.rip = false;
    return m;
}

static GtMem mxi(int base, int index, int scale, int32_t disp) {
    GtMem m;
    m.base = base;
    m.index = index;
    m.scale = scale;
    m.disp = disp;
    m.rip = false;
    return m;
}

static GtMem mrip(void) { return mxi(-1, -1, 1, 0); }

static uint32_t rlab(Rt *r) { return r->nlabels++; }

static void rbind(Rt *r, uint32_t lab) { r->labels[lab] = (uint32_t)r->b->len; }

static void rfix(Rt *r, uint32_t off, uint32_t lab) {
    r->fixes[r->nfix].off = off;
    r->fixes[r->nfix].label = lab;
    r->nfix++;
}

static void rjmp(Rt *r, uint32_t lab) {
    gt_x64_jmp_rel32(r->b, 0);
    rfix(r, (uint32_t)r->b->len - 4, lab);
}

static void rjcc(Rt *r, GtCond c, uint32_t lab) {
    gt_x64_jcc_rel32(r->b, c, 0);
    rfix(r, (uint32_t)r->b->len - 4, lab);
}

static void rrel(Rt *r, uint32_t off, GtRelocKind kind, const char *sym) {
    r->rels[r->nrel].off = off;
    r->rels[r->nrel].kind = (uint8_t)kind;
    snprintf(r->rels[r->nrel].sym, sizeof(r->rels[r->nrel].sym), "%s", sym);
    r->nrel++;
}

/* 内部调用 __gt_write（REL32，链接器解析同名符号） */
static void call_write(Rt *r) {
    gt_x64_call_rel32(r->b, 0);
    rrel(r, (uint32_t)r->b->len - 4, GT_RELOC_REL32, "__gt_write");
}

static void rt_init(Rt *r, const GtAbi *abi) {
    memset(r, 0, sizeof(*r));
    r->b = gt_buf_new();
    r->mode = (abi->bits == 32) ? M32 : M64;
    r->kind = abi->kind;
    r->bits = abi->bits;
}

static void emit_write(Rt *r) {
    GtBuf *b = r->b;
    if (r->kind == GT_ABI_SYSV64) {
        gt_x64_mov_rr(b, M64, GT_RDX, GT_RSI);
        gt_x64_mov_rr(b, M64, GT_RSI, GT_RDI);
        gt_x64_mov_ri(b, M32, GT_RDI, 1);
        gt_x64_mov_ri(b, M32, GT_RAX, 1);
        gt_x64_syscall(b);
        gt_x64_ret(b);
        return;
    }
    if (r->kind == GT_ABI_SYSV32) {
        GtMem mb = mm(GT_RSP, 8);
        GtMem ml = mm(GT_RSP, 12);
        gt_x64_push(b, M32, GT_RBX);
        gt_x64_mov_r_m(b, M32, GT_RCX, &mb, 8);
        gt_x64_mov_r_m(b, M32, GT_RDX, &ml, 8);
        gt_x64_mov_ri(b, M32, GT_RBX, 1);
        gt_x64_mov_ri(b, M32, GT_RAX, 4);
        gt_x64_int80(b);
        gt_x64_pop(b, M32, GT_RBX);
        gt_x64_ret(b);
        return;
    }
    if (r->kind == GT_ABI_WIN64) {
        GtMem sbuf = mm(GT_RSP, 0x30);
        GtMem slen = mm(GT_RSP, 0x38);
        GtMem swr = mm(GT_RSP, 0x28);
        GtMem fifth = mm(GT_RSP, 0x20);
        GtMem ripm = mrip();
        ripm.rip = true;
        gt_x64_alu_ri(b, M64, GT_ALU_SUB, GT_RSP, 0x48);
        gt_x64_mov_m_r(b, M64, &sbuf, GT_RCX, 8);
        gt_x64_mov_m_r(b, M64, &slen, GT_RDX, 8);
        gt_x64_mov_ri(b, M32, GT_RCX, (uint64_t)(int64_t)-11);
        gt_x64_call_mem(b, M64, &ripm);
        rrel(r, (uint32_t)b->len - 4, GT_RELOC_REL32, "__imp_GetStdHandle");
        gt_x64_mov_rr(b, M64, GT_RCX, GT_RAX);
        gt_x64_mov_r_m(b, M64, GT_RDX, &sbuf, 8);
        gt_x64_mov_r_m(b, M64, GT_R8, &slen, 8);
        gt_x64_lea(b, M64, GT_R9, &swr);
        gt_x64_mov_m_imm32(b, M64, &fifth, 0, 8);
        gt_x64_call_mem(b, M64, &ripm);
        rrel(r, (uint32_t)b->len - 4, GT_RELOC_REL32, "__imp_WriteFile");
        gt_x64_alu_ri(b, M64, GT_ALU_ADD, GT_RSP, 0x48);
        gt_x64_ret(b);
        return;
    }
    /* Win32：cdecl 调用 stdcall 导入，压栈顺序 5..1 */
    {
        GtMem len20 = mm(GT_RSP, 20);
        GtMem buf20 = mm(GT_RSP, 20);
        GtMem absm = mm(-1, 0);
        gt_x64_push(b, M32, GT_RBX);
        gt_x64_push_imm(b, -11);
        gt_x64_call_mem(b, M32, &absm);
        rrel(r, (uint32_t)b->len - 4, GT_RELOC_ABS32, "__imp_GetStdHandle");
        gt_x64_mov_rr(b, M32, GT_RBX, GT_RAX);
        gt_x64_push_imm(b, 0);
        gt_x64_push_imm(b, 0);
        rrel(r, (uint32_t)b->len - 4, GT_RELOC_ABS32, "__gt_written");
        gt_x64_push_mem(b, M32, &len20);
        gt_x64_push_mem(b, M32, &buf20);
        gt_x64_push(b, M32, GT_RBX);
        gt_x64_call_mem(b, M32, &absm);
        rrel(r, (uint32_t)b->len - 4, GT_RELOC_ABS32, "__imp_WriteFile");
        gt_x64_pop(b, M32, GT_RBX);
        gt_x64_ret(b);
    }
}

static void emit_puts(Rt *r) {
    GtBuf *b = r->b;
    uint32_t L = rlab(r), D = rlab(r);
    if (r->bits == 64) {
        if (r->kind == GT_ABI_WIN64) {
            gt_x64_alu_ri(b, M64, GT_ALU_SUB, GT_RSP, 0x28);
            gt_x64_mov_rr(b, M64, GT_R11, GT_RCX);
            gt_x64_mov_ri(b, M32, GT_RDX, 0);
            rbind(r, L);
            GtMem scan = mxi(GT_R11, GT_RDX, 1, 0);
            gt_x64_movzx_r_m(b, M64, GT_RAX, &scan, 1);
            gt_x64_test_rr(b, M32, GT_RAX, GT_RAX);
            rjcc(r, GT_CC_E, D);
            gt_x64_alu_ri(b, M64, GT_ALU_ADD, GT_RDX, 1);
            rjmp(r, L);
            rbind(r, D);
            gt_x64_mov_rr(b, M64, GT_RCX, GT_R11);
            call_write(r);
            gt_x64_alu_ri(b, M64, GT_ALU_ADD, GT_RSP, 0x28);
            gt_x64_ret(b);
        } else {
            gt_x64_mov_rr(b, M64, GT_RSI, GT_RDI);
            gt_x64_mov_ri(b, M32, GT_RDX, 0);
            rbind(r, L);
            GtMem scan = mxi(GT_RSI, GT_RDX, 1, 0);
            gt_x64_movzx_r_m(b, M64, GT_RAX, &scan, 1);
            gt_x64_test_rr(b, M32, GT_RAX, GT_RAX);
            rjcc(r, GT_CC_E, D);
            gt_x64_alu_ri(b, M64, GT_ALU_ADD, GT_RDX, 1);
            rjmp(r, L);
            rbind(r, D);
            gt_x64_mov_rr(b, M64, GT_RDI, GT_RSI);
            gt_x64_mov_rr(b, M64, GT_RSI, GT_RDX);
            call_write(r);
            gt_x64_ret(b);
        }
        return;
    }
    /* 32 位：参数在 [esp+4] */
    {
        GtMem arg = mm(GT_RSP, 4);
        gt_x64_mov_r_m(b, M32, GT_RCX, &arg, 8);
        gt_x64_mov_ri(b, M32, GT_RDX, 0);
        rbind(r, L);
        GtMem scan = mxi(GT_RCX, GT_RDX, 1, 0);
        gt_x64_movzx_r_m(b, M32, GT_RAX, &scan, 1);
        gt_x64_test_rr(b, M32, GT_RAX, GT_RAX);
        rjcc(r, GT_CC_E, D);
        gt_x64_alu_ri(b, M32, GT_ALU_ADD, GT_RDX, 1);
        rjmp(r, L);
        rbind(r, D);
        gt_x64_push(b, M32, GT_RDX);
        gt_x64_push(b, M32, GT_RCX);
        call_write(r);
        gt_x64_alu_ri(b, M32, GT_ALU_ADD, GT_RSP, 8);
        gt_x64_ret(b);
    }
}

static void emit_puti(Rt *r) {
    GtBuf *b = r->b;
    uint32_t P = rlab(r), L = rlab(r), W = rlab(r);
    if (r->bits == 64) {
        GtMem end = mm(GT_RSP, 0x60);
        GtMem dig = mm(GT_R11, 0);
        uint32_t frame = (r->kind == GT_ABI_WIN64) ? 0x78u : 0x68u;
        gt_x64_alu_ri(b, M64, GT_ALU_SUB, GT_RSP, (int32_t)frame);
        if (r->kind == GT_ABI_WIN64) {
            gt_x64_mov_rr(b, M64, GT_RAX, GT_RCX);
        } else {
            gt_x64_mov_rr(b, M64, GT_RAX, GT_RDI);
        }
        gt_x64_mov_ri(b, M64, GT_R10, 10);
        gt_x64_alu_rr(b, M64, GT_ALU_XOR, GT_R8, GT_R8);
        gt_x64_test_rr(b, M64, GT_RAX, GT_RAX);
        rjcc(r, GT_CC_NS, P);
        gt_x64_neg(b, M64, GT_RAX);
        gt_x64_mov_ri(b, M64, GT_R8, 1);
        rbind(r, P);
        gt_x64_lea(b, M64, GT_R11, &end);
        rbind(r, L);
        gt_x64_cqo(b, M64);
        gt_x64_idiv(b, M64, GT_R10);
        gt_x64_alu_ri(b, M64, GT_ALU_ADD, GT_RDX, 48);
        gt_x64_alu_ri(b, M64, GT_ALU_SUB, GT_R11, 1);
        gt_x64_mov_m_r(b, M64, &dig, GT_RDX, 1);
        gt_x64_test_rr(b, M64, GT_RAX, GT_RAX);
        rjcc(r, GT_CC_NE, L);
        gt_x64_test_rr(b, M64, GT_R8, GT_R8);
        rjcc(r, GT_CC_E, W);
        gt_x64_alu_ri(b, M64, GT_ALU_SUB, GT_R11, 1);
        gt_x64_mov_ri(b, M32, GT_RAX, 45);
        gt_x64_mov_m_r(b, M64, &dig, GT_RAX, 1);
        rbind(r, W);
        gt_x64_lea(b, M64, GT_RDX, &end);
        gt_x64_alu_rr(b, M64, GT_ALU_SUB, GT_RDX, GT_R11);
        if (r->kind == GT_ABI_WIN64) {
            gt_x64_mov_rr(b, M64, GT_RCX, GT_R11);
        } else {
            gt_x64_mov_rr(b, M64, GT_RDI, GT_R11);
            gt_x64_mov_rr(b, M64, GT_RSI, GT_RDX);
        }
        call_write(r);
        gt_x64_alu_ri(b, M64, GT_ALU_ADD, GT_RSP, (int32_t)frame);
        gt_x64_ret(b);
        return;
    }
    /* 32 位：缓冲区 32B(0..31) + 除数(32) + 负号标志(36) + 写入位置(40) */
    {
        GtMem arg = mm(GT_RSP, 72);
        GtMem divm = mm(GT_RSP, 32);
        GtMem negm = mm(GT_RSP, 36);
        GtMem idxm = mm(GT_RSP, 40);
        GtMem digm = mxi(GT_RSP, GT_RCX, 1, 0);
        gt_x64_push(b, M32, GT_RBX);
        gt_x64_alu_ri(b, M32, GT_ALU_SUB, GT_RSP, 64);
        gt_x64_mov_r_m(b, M32, GT_RAX, &arg, 8);
        gt_x64_mov_m_imm32(b, M32, &divm, 10, 4);
        gt_x64_mov_m_imm32(b, M32, &negm, 0, 4);
        gt_x64_mov_m_imm32(b, M32, &idxm, 32, 4);
        gt_x64_test_rr(b, M32, GT_RAX, GT_RAX);
        rjcc(r, GT_CC_NS, P);
        gt_x64_neg(b, M32, GT_RAX);
        gt_x64_mov_m_imm32(b, M32, &negm, 1, 4);
        rbind(r, P);
        rbind(r, L);
        gt_x64_cqo(b, M32);
        gt_x64_idiv_m(b, M32, &divm);
        gt_x64_alu_ri(b, M32, GT_ALU_ADD, GT_RDX, 48);
        gt_x64_mov_r_m(b, M32, GT_RCX, &idxm, 4);
        gt_x64_alu_ri(b, M32, GT_ALU_SUB, GT_RCX, 1);
        gt_x64_mov_m_r(b, M32, &idxm, GT_RCX, 4);
        gt_x64_mov_m_r(b, M32, &digm, GT_RDX, 1);
        gt_x64_test_rr(b, M32, GT_RAX, GT_RAX);
        rjcc(r, GT_CC_NE, L);
        gt_x64_mov_r_m(b, M32, GT_RCX, &negm, 4);
        gt_x64_test_rr(b, M32, GT_RCX, GT_RCX);
        rjcc(r, GT_CC_E, W);
        gt_x64_mov_r_m(b, M32, GT_RCX, &idxm, 4);
        gt_x64_alu_ri(b, M32, GT_ALU_SUB, GT_RCX, 1);
        gt_x64_mov_m_r(b, M32, &idxm, GT_RCX, 4);
        gt_x64_mov_ri(b, M32, GT_RDX, 45);
        gt_x64_mov_m_r(b, M32, &digm, GT_RDX, 1);
        rbind(r, W);
        gt_x64_mov_r_m(b, M32, GT_RCX, &idxm, 4);
        gt_x64_mov_ri(b, M32, GT_RDX, 32);
        gt_x64_alu_rr(b, M32, GT_ALU_SUB, GT_RDX, GT_RCX);
        gt_x64_lea(b, M32, GT_RAX, &digm);
        gt_x64_push(b, M32, GT_RDX);
        gt_x64_push(b, M32, GT_RAX);
        call_write(r);
        gt_x64_alu_ri(b, M32, GT_ALU_ADD, GT_RSP, 8);
        gt_x64_alu_ri(b, M32, GT_ALU_ADD, GT_RSP, 64);
        gt_x64_pop(b, M32, GT_RBX);
        gt_x64_ret(b);
    }
}

/* ---------------- 浮点运行时（仅 64 位目标） ---------------- */

static uint64_t d64_bits(double d) {
    uint64_t u;
    memcpy(&u, &d, sizeof(u));
    return u;
}

static void rt_arg0(Rt *r, int dst) {
    int reg = (r->kind == GT_ABI_WIN64) ? GT_RCX : GT_RDI;
    if (reg != dst) gt_x64_mov_rr(r->b, M64, dst, reg);
}

static void rt_arg1(Rt *r, int dst) {
    int reg = (r->kind == GT_ABI_WIN64) ? GT_RDX : GT_RSI;
    if (reg != dst) gt_x64_mov_rr(r->b, M64, dst, reg);
}

static void load_dbl(Rt *r, int xmm, double d) {
    gt_x64_mov_ri(r->b, M64, GT_RAX, d64_bits(d));
    gt_x64_movq_xmm_r(r->b, xmm, GT_RAX);
}

static void emit_fbin(Rt *r, const GtAbi *abi, int is32, uint8_t opcode) {
    rt_init(r, abi);
    rt_arg0(r, GT_RAX);
    if (is32) gt_x64_movd_xmm_r(r->b, 0, GT_RAX);
    else gt_x64_movq_xmm_r(r->b, 0, GT_RAX);
    rt_arg1(r, GT_RAX);
    if (is32) gt_x64_movd_xmm_r(r->b, 1, GT_RAX);
    else gt_x64_movq_xmm_r(r->b, 1, GT_RAX);
    gt_x64_sse_binop(r->b, is32 ? 0xF3 : 0xF2, opcode, 0, 1);
    if (is32) gt_x64_movd_r_xmm(r->b, 0, GT_RAX);
    else gt_x64_movq_r_xmm(r->b, 0, GT_RAX);
    gt_x64_ret(r->b);
}

/* 浮点取整除法：floor(a/b) */
static void emit_floordiv(Rt *r, const GtAbi *abi, int is32) {
    rt_init(r, abi);
    rt_arg0(r, GT_RAX);
    if (is32) gt_x64_movd_xmm_r(r->b, 0, GT_RAX);
    else gt_x64_movq_xmm_r(r->b, 0, GT_RAX);
    rt_arg1(r, GT_RAX);
    if (is32) gt_x64_movd_xmm_r(r->b, 1, GT_RAX);
    else gt_x64_movq_xmm_r(r->b, 1, GT_RAX);
    /* xmm2 = a，xmm0 = a/b */
    gt_x64_sse_binop(r->b, is32 ? 0xF3 : 0xF2, 0x10, 2, 0); /* movss/movsd xmm2, xmm0 */
    gt_x64_sse_binop(r->b, is32 ? 0xF3 : 0xF2, 0x5E, 0, 1);
    if (is32) gt_x64_cvttss2si(r->b, M64, GT_RAX, 0);
    else gt_x64_cvttsd2si(r->b, M64, GT_RAX, 0);
    if (is32) gt_x64_cvtsi2ss(r->b, M64, 3, GT_RAX);
    else gt_x64_cvtsi2sd(r->b, M64, 3, GT_RAX);
    gt_x64_sse_binop(r->b, is32 ? 0xF3 : 0xF2, 0x59, 3, 1); /* t = trunc*q */
    gt_x64_ucomisd(r->b, 3, 2);
    if (is32) gt_x64_ucomiss(r->b, 3, 2);
    else gt_x64_ucomisd(r->b, 3, 2);
    {
        uint32_t done = rlab(r);
        rjcc(r, GT_CC_BE, done); /* t <= a → floor 已正确 */
        gt_x64_alu_ri(r->b, M64, GT_ALU_SUB, GT_RAX, 1);
        rbind(r, done);
    }
    if (is32) gt_x64_cvtsi2ss(r->b, M64, 0, GT_RAX);
    else gt_x64_cvtsi2sd(r->b, M64, 0, GT_RAX);
    if (is32) gt_x64_movd_r_xmm(r->b, 0, GT_RAX);
    else gt_x64_movq_r_xmm(r->b, 0, GT_RAX);
    gt_x64_ret(r->b);
}

static void emit_fcmp(Rt *r, const GtAbi *abi, int is32, GtCond cc, int unord_true) {
    uint32_t unord = rlab(r), done = rlab(r);
    rt_init(r, abi);
    rt_arg0(r, GT_RAX);
    if (is32) gt_x64_movd_xmm_r(r->b, 0, GT_RAX);
    else gt_x64_movq_xmm_r(r->b, 0, GT_RAX);
    rt_arg1(r, GT_RAX);
    if (is32) gt_x64_movd_xmm_r(r->b, 1, GT_RAX);
    else gt_x64_movq_xmm_r(r->b, 1, GT_RAX);
    gt_x64_alu_rr(r->b, M64, GT_ALU_XOR, GT_RAX, GT_RAX);
    if (is32) gt_x64_ucomiss(r->b, 0, 1);
    else gt_x64_ucomisd(r->b, 0, 1);
    rjcc(r, GT_CC_P, unord);
    gt_x64_setcc(r->b, cc, GT_RAX);
    rjmp(r, done);
    rbind(r, unord);
    gt_x64_mov_ri(r->b, M32, GT_RAX, unord_true ? 1 : 0);
    rbind(r, done);
    gt_x64_ret(r->b);
}

static void emit_conv(Rt *r, const GtAbi *abi, int kind) {
    rt_init(r, abi);
    rt_arg0(r, GT_RAX);
    switch (kind) {
    case 0: /* i64 → f64 */
        gt_x64_cvtsi2sd(r->b, M64, 0, GT_RAX);
        gt_x64_movq_r_xmm(r->b, 0, GT_RAX);
        break;
    case 1: /* i64 → f32 */
        gt_x64_cvtsi2ss(r->b, M64, 0, GT_RAX);
        gt_x64_movd_r_xmm(r->b, 0, GT_RAX);
        break;
    case 2: /* f64 → i64 */
        gt_x64_movq_xmm_r(r->b, 0, GT_RAX);
        gt_x64_cvttsd2si(r->b, M64, GT_RAX, 0);
        break;
    case 3: /* f32 → i64 */
        gt_x64_movd_xmm_r(r->b, 0, GT_RAX);
        gt_x64_cvttss2si(r->b, M64, GT_RAX, 0);
        break;
    case 4: /* f64 → f32 */
        gt_x64_movq_xmm_r(r->b, 0, GT_RAX);
        gt_x64_cvtsd2ss(r->b, 0, 0);
        gt_x64_movd_r_xmm(r->b, 0, GT_RAX);
        break;
    default: /* f32 → f64 */
        gt_x64_movd_xmm_r(r->b, 0, GT_RAX);
        gt_x64_cvtss2sd(r->b, 0, 0);
        gt_x64_movq_r_xmm(r->b, 0, GT_RAX);
        break;
    }
    gt_x64_ret(r->b);
}

/* 浮点真值：非 0（NaN 视为真） */
static void emit_ftruth(Rt *r, const GtAbi *abi, int is32) {
    uint32_t t = rlab(r), done = rlab(r);
    rt_init(r, abi);
    rt_arg0(r, GT_RAX);
    if (is32) gt_x64_movd_xmm_r(r->b, 0, GT_RAX);
    else gt_x64_movq_xmm_r(r->b, 0, GT_RAX);
    gt_x64_mov_ri(r->b, M64, GT_RAX, 0);
    if (is32) gt_x64_movd_xmm_r(r->b, 1, GT_RAX);
    else gt_x64_movq_xmm_r(r->b, 1, GT_RAX);
    gt_x64_alu_rr(r->b, M64, GT_ALU_XOR, GT_RAX, GT_RAX);
    if (is32) gt_x64_ucomiss(r->b, 0, 1);
    else gt_x64_ucomisd(r->b, 0, 1);
    rjcc(r, GT_CC_P, t);
    gt_x64_setcc(r->b, GT_CC_NE, GT_RAX);
    rjmp(r, done);
    rbind(r, t);
    gt_x64_mov_ri(r->b, M32, GT_RAX, 1);
    rbind(r, done);
    gt_x64_ret(r->b);
}

/* 向输出缓冲区写一个字节（RDI 为游标，RAX 被占用） */
/* 取内存操作数的稳定指针（顺序使用，避免取 rvalue 地址） */
static GtMem *mmp(int base, int32_t disp) {
    static GtMem m;
    m = mm(base, disp);
    return &m;
}

static void pf_put(Rt *r, int ch) {
    gt_x64_mov_ri(r->b, M32, GT_RAX, (uint64_t)(unsigned char)ch);
    gt_x64_mov_m_r(r->b, M64, mmp(GT_RDI, 0), GT_RAX, 1);
    gt_x64_alu_ri(r->b, M64, GT_ALU_ADD, GT_RDI, 1);
}

/* 把 R9 的十进制数字写入 [rsp, 0x20) 尾部，并补前导零到 target 位 */
static void pf_digits(Rt *r, int target) {
    uint32_t gen = rlab(r), pad = rlab(r);
    GtMem end = mm(GT_RSP, 0x20);
    gt_x64_lea(r->b, M64, GT_R11, &end);
    gt_x64_mov_rr(r->b, M64, GT_RAX, GT_R9);
    gt_x64_mov_ri(r->b, M64, GT_RCX, 10);
    rbind(r, gen);
    gt_x64_cqo(r->b, M64);
    gt_x64_idiv(r->b, M64, GT_RCX);
    gt_x64_alu_ri(r->b, M64, GT_ALU_ADD, GT_RDX, 48);
    gt_x64_alu_ri(r->b, M64, GT_ALU_SUB, GT_R11, 1);
    gt_x64_mov_m_r(r->b, M64, mmp(GT_R11, 0), GT_RDX, 1);
    gt_x64_test_rr(r->b, M64, GT_RAX, GT_RAX);
    rjcc(r, GT_CC_NE, gen);
    rbind(r, pad);
    gt_x64_lea(r->b, M64, GT_RAX, &end);
    gt_x64_alu_rr(r->b, M64, GT_ALU_SUB, GT_RAX, GT_R11);
    gt_x64_alu_ri(r->b, M64, GT_ALU_CMP, GT_RAX, target);
    {
        uint32_t none = rlab(r);
        rjcc(r, GT_CC_AE, none);
        gt_x64_alu_ri(r->b, M64, GT_ALU_SUB, GT_R11, 1);
        gt_x64_mov_ri(r->b, M32, GT_RAX, '0');
        gt_x64_mov_m_r(r->b, M64, mmp(GT_R11, 0), GT_RAX, 1);
        rjmp(r, pad);
        rbind(r, none);
    }
}

/* 小数末尾零修剪：RSI 指向 '.'（0 表示无小数点），RDI 为输出末尾 */
static void pf_trim(Rt *r, uint32_t done) {
    uint32_t loop = rlab(r), end = rlab(r);
    rjcc(r, GT_CC_E, done); /* 在调用前先 cmp rsi,0 */
    rbind(r, loop);
    gt_x64_lea(r->b, M64, GT_RAX, mmp(GT_RSI, 1));
    gt_x64_alu_rr(r->b, M64, GT_ALU_CMP, GT_RDI, GT_RAX);
    rjcc(r, GT_CC_BE, end);
    gt_x64_movzx_r_m(r->b, M64, GT_RAX, mmp(GT_RDI, -1), 1);
    gt_x64_alu_ri(r->b, M64, GT_ALU_CMP, GT_RAX, '0');
    rjcc(r, GT_CC_NE, end);
    gt_x64_alu_ri(r->b, M64, GT_ALU_SUB, GT_RDI, 1);
    rjmp(r, loop);
    rbind(r, end);
    gt_x64_lea(r->b, M64, GT_RAX, mmp(GT_RSI, 1));
    gt_x64_alu_rr(r->b, M64, GT_ALU_CMP, GT_RDI, GT_RAX);
    {
        uint32_t keep = rlab(r);
        rjcc(r, GT_CC_NE, keep);
        gt_x64_mov_rr(r->b, M64, GT_RDI, GT_RSI);
        rbind(r, keep);
    }
}

/* 输出浮点（%g 风格：6 位有效数字，指数超出 [-4,6) 时科学计数法） */
static void emit_putf(Rt *r, const GtAbi *abi, int is32) {
    GtBuf *b;
    uint32_t L_NAN, L_FIN, L_NZ, L_GE10, L_GE10D, L_LT1, L_NORM, L_SCI, L_KLOOP, L_KDONE;
    uint32_t L_FC1, L_FC2, L_FCN, L_FDOT, L_FNODOT, L_DONE;
    uint32_t L_ZLOOP, L_ZLOOPD, L_SC1, L_SC2, L_SCDOT, L_EDUMP, L_EGEN, L_EPAD, L_ECOPY;
    int win64 = (abi->kind == GT_ABI_WIN64);
    rt_init(r, abi);
    b = r->b;
    L_NAN = rlab(r);
    L_FIN = rlab(r);
    L_NZ = rlab(r);
    L_GE10 = rlab(r);
    L_GE10D = rlab(r);
    L_LT1 = rlab(r);
    L_NORM = rlab(r);
    L_SCI = rlab(r);
    L_KLOOP = rlab(r);
    L_KDONE = rlab(r);
    L_FC1 = rlab(r);
    L_FC2 = rlab(r);
    L_FCN = rlab(r);
    L_FDOT = rlab(r);
    L_FNODOT = rlab(r);
    L_DONE = rlab(r);
    L_ZLOOP = rlab(r);
    L_ZLOOPD = rlab(r);
    L_SC1 = rlab(r);
    L_SC2 = rlab(r);
    L_SCDOT = rlab(r);
    L_EDUMP = rlab(r);
    L_EGEN = rlab(r);
    L_EPAD = rlab(r);
    L_ECOPY = rlab(r);

    rt_arg0(r, GT_RAX);
    if (is32) {
        gt_x64_movd_xmm_r(b, 0, GT_RAX);
        gt_x64_cvtss2sd(b, 0, 0);
        gt_x64_movq_r_xmm(b, 0, GT_RAX);
    }
    gt_x64_alu_ri(b, M64, GT_ALU_SUB, GT_RSP, 0x108);
    gt_x64_mov_rr(b, M64, GT_R9, GT_RAX);   /* bits */
    gt_x64_mov_rr(b, M64, GT_R8, GT_R9);
    gt_x64_shift_imm(b, M64, GT_SHIFT_SHR, GT_R8, 63); /* sign */
    gt_x64_shift_imm(b, M64, GT_SHIFT_SHL, GT_R9, 1);
    gt_x64_shift_imm(b, M64, GT_SHIFT_SHR, GT_R9, 1); /* abs bits */
    /* 指数全 1？ */
    gt_x64_mov_rr(b, M64, GT_R10, GT_R9);
    gt_x64_shift_imm(b, M64, GT_SHIFT_SHR, GT_R10, 52);
    gt_x64_alu_ri(b, M64, GT_ALU_CMP, GT_R10, 0x7FF);
    rjcc(r, GT_CC_NE, L_FIN);
    gt_x64_mov_rr(b, M64, GT_R10, GT_R9);
    gt_x64_shift_imm(b, M64, GT_SHIFT_SHL, GT_R10, 12);
    gt_x64_shift_imm(b, M64, GT_SHIFT_SHR, GT_R10, 12);
    gt_x64_test_rr(b, M64, GT_R10, GT_R10);
    rjcc(r, GT_CC_NE, L_NAN);
    /* inf */
    gt_x64_lea(b, M64, GT_RDI, mmp(GT_RSP, 0x20));
    {
        uint32_t nos = rlab(r);
        gt_x64_test_rr(b, M64, GT_R8, GT_R8);
        rjcc(r, GT_CC_E, nos);
        pf_put(r, '-');
        rbind(r, nos);
    }
    pf_put(r, 'i');
    pf_put(r, 'n');
    pf_put(r, 'f');
    rjmp(r, L_DONE);
    rbind(r, L_NAN);
    gt_x64_lea(b, M64, GT_RDI, mmp(GT_RSP, 0x20));
    pf_put(r, 'n');
    pf_put(r, 'a');
    pf_put(r, 'n');
    rjmp(r, L_DONE);
    rbind(r, L_FIN);
    gt_x64_lea(b, M64, GT_RDI, mmp(GT_RSP, 0x20));
    {
        uint32_t nos = rlab(r);
        gt_x64_test_rr(b, M64, GT_R8, GT_R8);
        rjcc(r, GT_CC_E, nos);
        pf_put(r, '-');
        rbind(r, nos);
    }
    gt_x64_movq_xmm_r(b, 0, GT_R9);
    gt_x64_test_rr(b, M64, GT_R9, GT_R9);
    rjcc(r, GT_CC_NE, L_NZ);
    pf_put(r, '0');
    rjmp(r, L_DONE);
    /* 归一化到 [1,10)，指数存 R8 */
    rbind(r, L_NZ);
    gt_x64_alu_rr(b, M64, GT_ALU_XOR, GT_R8, GT_R8);
    rbind(r, L_GE10);
    load_dbl(r, 1, 10.0);
    gt_x64_ucomisd(b, 0, 1);
    rjcc(r, GT_CC_B, L_GE10D);
    gt_x64_divsd(b, 0, 1);
    gt_x64_alu_ri(b, M64, GT_ALU_ADD, GT_R8, 1);
    rjmp(r, L_GE10);
    rbind(r, L_GE10D);
    rbind(r, L_LT1);
    load_dbl(r, 1, 1.0);
    gt_x64_ucomisd(b, 0, 1);
    rjcc(r, GT_CC_AE, L_NORM);
    load_dbl(r, 1, 10.0);
    gt_x64_mulsd(b, 0, 1);
    gt_x64_alu_ri(b, M64, GT_ALU_SUB, GT_R8, 1);
    rjmp(r, L_LT1);
    rbind(r, L_NORM);
    gt_x64_alu_ri(b, M64, GT_ALU_CMP, GT_R8, -4);
    rjcc(r, GT_CC_L, L_SCI);
    gt_x64_alu_ri(b, M64, GT_ALU_CMP, GT_R8, 6);
    rjcc(r, GT_CC_GE, L_SCI);
    /* 定点：k = 5 - exp */
    gt_x64_mov_ri(b, M64, GT_RCX, 5);
    gt_x64_alu_rr(b, M64, GT_ALU_SUB, GT_RCX, GT_R8);
    gt_x64_mov_ri(b, M64, GT_RAX, 1);
    rbind(r, L_KLOOP);
    gt_x64_test_rr(b, M64, GT_RCX, GT_RCX);
    rjcc(r, GT_CC_E, L_KDONE);
    gt_x64_imul_ri(b, M64, GT_RAX, GT_RAX, 10);
    gt_x64_alu_ri(b, M64, GT_ALU_SUB, GT_RCX, 1);
    rjmp(r, L_KLOOP);
    rbind(r, L_KDONE);
    gt_x64_cvtsi2sd(b, M64, 1, GT_RAX);
    gt_x64_movq_xmm_r(b, 2, GT_R9);
    gt_x64_mulsd(b, 2, 1);
    load_dbl(r, 1, 0.5);
    gt_x64_addsd(b, 2, 1);
    gt_x64_cvttsd2si(b, M64, GT_R9, 2);
    gt_x64_alu_ri(b, M64, GT_ALU_CMP, GT_R9, 1000000);
    rjcc(r, GT_CC_GE, L_SCI);
    pf_digits(r, 6);
    gt_x64_mov_rr(b, M64, GT_R10, GT_R8);
    gt_x64_alu_ri(b, M64, GT_ALU_ADD, GT_R10, 1); /* p */
    gt_x64_test_rr(b, M64, GT_R10, GT_R10);
    {
        uint32_t pos = rlab(r);
        rjcc(r, GT_CC_G, pos);
        /* p <= 0：0. 后补零 */
        pf_put(r, '0');
        pf_put(r, '.');
        gt_x64_mov_rr(b, M64, GT_RSI, GT_RDI);
        gt_x64_alu_ri(b, M64, GT_ALU_SUB, GT_RSI, 1);
        gt_x64_alu_rr(b, M64, GT_ALU_XOR, GT_RCX, GT_RCX);
        rbind(r, L_ZLOOP);
        gt_x64_mov_rr(b, M64, GT_RAX, GT_RCX);
        gt_x64_alu_rr(b, M64, GT_ALU_ADD, GT_RAX, GT_R10); /* rax = rcx + p = rcx - zeros */
        gt_x64_test_rr(b, M64, GT_RAX, GT_RAX);
        rjcc(r, GT_CC_GE, L_ZLOOPD);
        pf_put(r, '0');
        gt_x64_alu_ri(b, M64, GT_ALU_ADD, GT_RCX, 1);
        rjmp(r, L_ZLOOP);
        rbind(r, L_ZLOOPD);
        /* 输出全部 6 位 */
        gt_x64_alu_rr(b, M64, GT_ALU_XOR, GT_RCX, GT_RCX);
        rbind(r, L_FCN);
        {
            GtMem dref;
            gt_x64_mov_rr(b, M64, GT_RAX, GT_R11);
            gt_x64_alu_rr(b, M64, GT_ALU_ADD, GT_RAX, GT_RCX);
            dref = mm(GT_RAX, 0);
            gt_x64_movzx_r_m(b, M64, GT_RAX, &dref, 1);
            gt_x64_mov_m_r(b, M64, mmp(GT_RDI, 0), GT_RAX, 1);
            gt_x64_alu_ri(b, M64, GT_ALU_ADD, GT_RDI, 1);
        }
        gt_x64_alu_ri(b, M64, GT_ALU_ADD, GT_RCX, 1);
        gt_x64_alu_ri(b, M64, GT_ALU_CMP, GT_RCX, 6);
        rjcc(r, GT_CC_B, L_FCN);
        rjmp(r, L_FDOT);
        rbind(r, pos);
    }
    /* p >= 1：前 p 位为整数部分 */
    gt_x64_alu_rr(b, M64, GT_ALU_XOR, GT_RCX, GT_RCX);
    rbind(r, L_FC1);
    {
        GtMem dref;
        gt_x64_mov_rr(b, M64, GT_RAX, GT_R11);
        gt_x64_alu_rr(b, M64, GT_ALU_ADD, GT_RAX, GT_RCX);
        dref = mm(GT_RAX, 0);
        gt_x64_movzx_r_m(b, M64, GT_RAX, &dref, 1);
        gt_x64_mov_m_r(b, M64, mmp(GT_RDI, 0), GT_RAX, 1);
        gt_x64_alu_ri(b, M64, GT_ALU_ADD, GT_RDI, 1);
    }
    gt_x64_alu_ri(b, M64, GT_ALU_ADD, GT_RCX, 1);
    gt_x64_alu_rr(b, M64, GT_ALU_CMP, GT_RCX, GT_R10);
    rjcc(r, GT_CC_B, L_FC1);
    gt_x64_alu_ri(b, M64, GT_ALU_CMP, GT_R10, 6);
    rjcc(r, GT_CC_GE, L_FNODOT);
    pf_put(r, '.');
    gt_x64_mov_rr(b, M64, GT_RSI, GT_RDI);
    gt_x64_alu_ri(b, M64, GT_ALU_SUB, GT_RSI, 1);
    rbind(r, L_FC2);
    {
        GtMem dref;
        gt_x64_mov_rr(b, M64, GT_RAX, GT_R11);
        gt_x64_alu_rr(b, M64, GT_ALU_ADD, GT_RAX, GT_RCX);
        dref = mm(GT_RAX, 0);
        gt_x64_movzx_r_m(b, M64, GT_RAX, &dref, 1);
        gt_x64_mov_m_r(b, M64, mmp(GT_RDI, 0), GT_RAX, 1);
        gt_x64_alu_ri(b, M64, GT_ALU_ADD, GT_RDI, 1);
    }
    gt_x64_alu_ri(b, M64, GT_ALU_ADD, GT_RCX, 1);
    gt_x64_alu_ri(b, M64, GT_ALU_CMP, GT_RCX, 6);
    rjcc(r, GT_CC_B, L_FC2);
    rjmp(r, L_FDOT);
    rbind(r, L_FNODOT);
    gt_x64_alu_rr(b, M64, GT_ALU_XOR, GT_RSI, GT_RSI);
    rjmp(r, L_FDOT);
    rbind(r, L_FDOT);
    gt_x64_test_rr(b, M64, GT_RSI, GT_RSI);
    rjcc(r, GT_CC_E, L_DONE);
    pf_trim(r, L_DONE);
    rjmp(r, L_DONE);
    /* 科学计数法：xmm0 尾数、R8 指数 */
    rbind(r, L_SCI);
    load_dbl(r, 1, 1e6);
    gt_x64_mulsd(b, 0, 1);
    load_dbl(r, 1, 0.5);
    gt_x64_addsd(b, 0, 1);
    gt_x64_cvttsd2si(b, M64, GT_R9, 0);
    gt_x64_alu_ri(b, M64, GT_ALU_CMP, GT_R9, 10000000);
    {
        uint32_t noc = rlab(r);
        rjcc(r, GT_CC_L, noc);
        gt_x64_mov_ri(b, M64, GT_RCX, 10);
        gt_x64_cqo(b, M64);
        gt_x64_idiv(b, M64, GT_RCX);
        gt_x64_mov_rr(b, M64, GT_R9, GT_RAX);
        gt_x64_alu_ri(b, M64, GT_ALU_ADD, GT_R8, 1);
        rbind(r, noc);
    }
    pf_digits(r, 7);
    /* d.dddddd */
    {
        GtMem dref = mm(GT_R11, 0);
        gt_x64_movzx_r_m(b, M64, GT_RAX, &dref, 1);
        gt_x64_mov_m_r(b, M64, mmp(GT_RDI, 0), GT_RAX, 1);
        gt_x64_alu_ri(b, M64, GT_ALU_ADD, GT_RDI, 1);
    }
    pf_put(r, '.');
    gt_x64_mov_rr(b, M64, GT_RSI, GT_RDI);
    gt_x64_alu_ri(b, M64, GT_ALU_SUB, GT_RSI, 1);
    gt_x64_mov_ri(b, M64, GT_RCX, 1);
    rbind(r, L_SC1);
    {
        GtMem dref;
        gt_x64_mov_rr(b, M64, GT_RAX, GT_R11);
        gt_x64_alu_rr(b, M64, GT_ALU_ADD, GT_RAX, GT_RCX);
        dref = mm(GT_RAX, 0);
        gt_x64_movzx_r_m(b, M64, GT_RAX, &dref, 1);
        gt_x64_mov_m_r(b, M64, mmp(GT_RDI, 0), GT_RAX, 1);
        gt_x64_alu_ri(b, M64, GT_ALU_ADD, GT_RDI, 1);
    }
    gt_x64_alu_ri(b, M64, GT_ALU_ADD, GT_RCX, 1);
    gt_x64_alu_ri(b, M64, GT_ALU_CMP, GT_RCX, 7);
    rjcc(r, GT_CC_B, L_SC1);
    gt_x64_test_rr(b, M64, GT_RSI, GT_RSI);
    rjcc(r, GT_CC_E, L_SC2);
    pf_trim(r, L_SC2);
    rbind(r, L_SC2);
    pf_put(r, 'e');
    gt_x64_test_rr(b, M64, GT_R8, GT_R8);
    {
        uint32_t epos = rlab(r);
        rjcc(r, GT_CC_NS, epos);
        pf_put(r, '-');
        gt_x64_neg(b, M64, GT_R8);
        rjmp(r, L_EDUMP);
        rbind(r, epos);
        pf_put(r, '+');
    }
    rbind(r, L_EDUMP);
    {
        GtMem end = mm(GT_RSP, 0x20);
        gt_x64_lea(b, M64, GT_R11, &end);
        gt_x64_mov_rr(b, M64, GT_RAX, GT_R8);
        gt_x64_mov_ri(b, M64, GT_RCX, 10);
        rbind(r, L_EGEN);
        gt_x64_cqo(b, M64);
        gt_x64_idiv(b, M64, GT_RCX);
        gt_x64_alu_ri(b, M64, GT_ALU_ADD, GT_RDX, 48);
        gt_x64_alu_ri(b, M64, GT_ALU_SUB, GT_R11, 1);
        gt_x64_mov_m_r(b, M64, mmp(GT_R11, 0), GT_RDX, 1);
        gt_x64_test_rr(b, M64, GT_RAX, GT_RAX);
        rjcc(r, GT_CC_NE, L_EGEN);
        rbind(r, L_EPAD);
        gt_x64_lea(b, M64, GT_RAX, &end);
        gt_x64_alu_rr(b, M64, GT_ALU_SUB, GT_RAX, GT_R11);
        gt_x64_alu_ri(b, M64, GT_ALU_CMP, GT_RAX, 2);
        {
            uint32_t nopad = rlab(r);
            rjcc(r, GT_CC_AE, nopad);
            gt_x64_alu_ri(b, M64, GT_ALU_SUB, GT_R11, 1);
            gt_x64_mov_ri(b, M32, GT_RAX, '0');
            gt_x64_mov_m_r(b, M64, mmp(GT_R11, 0), GT_RAX, 1);
            rjmp(r, L_EPAD);
            rbind(r, nopad);
        }
        rbind(r, L_ECOPY);
        gt_x64_lea(b, M64, GT_RAX, &end);
        gt_x64_alu_rr(b, M64, GT_ALU_CMP, GT_R11, GT_RAX);
        {
            uint32_t ecopyd = rlab(r);
            rjcc(r, GT_CC_AE, ecopyd);
            gt_x64_movzx_r_m(b, M64, GT_RAX, mmp(GT_R11, 0), 1);
            gt_x64_mov_m_r(b, M64, mmp(GT_RDI, 0), GT_RAX, 1);
            gt_x64_alu_ri(b, M64, GT_ALU_ADD, GT_RDI, 1);
            gt_x64_alu_ri(b, M64, GT_ALU_ADD, GT_R11, 1);
            rjmp(r, L_ECOPY);
            rbind(r, ecopyd);
        }
    }
    /* 写出并返回 */
    rbind(r, L_DONE);
    {
        GtMem base = mm(GT_RSP, 0x20);
        gt_x64_lea(b, M64, GT_RAX, &base);
        gt_x64_mov_rr(b, M64, GT_RDX, GT_RDI);
        gt_x64_alu_rr(b, M64, GT_ALU_SUB, GT_RDX, GT_RAX);
        if (win64) {
            gt_x64_mov_rr(b, M64, GT_RCX, GT_RAX);
        } else {
            gt_x64_mov_rr(b, M64, GT_RDI, GT_RAX);
            gt_x64_mov_rr(b, M64, GT_RSI, GT_RDX);
        }
        call_write(r);
        gt_x64_alu_ri(b, M64, GT_ALU_ADD, GT_RSP, 0x108);
        gt_x64_ret(b);
    }
    (void)L_SCDOT;
}

static int find_section(const GtObject *o, const char *name) {
    uint32_t i;
    for (i = 0; i < o->nsections; i++) {
        if (strcmp(o->sections[i].name, name) == 0) return (int)i;
    }
    return -1;
}

static void finish_fn(Rt *r, GtObject *obj, const char *name) {
    uint32_t off, i;
    /* 局部标签回填 */
    for (i = 0; i < r->nfix; i++) {
        int32_t disp = (int32_t)r->labels[r->fixes[i].label] - (int32_t)(r->fixes[i].off + 4);
        memcpy(r->b->data + r->fixes[i].off, &disp, 4);
    }
    off = gt_obj_reserve(obj, 0, (uint32_t)r->b->len);
    gt_obj_write_bytes(obj, 0, off, r->b->data, (uint32_t)r->b->len);
    for (i = 0; i < r->nrel; i++) {
        gt_obj_add_reloc(obj, 0, off + r->rels[i].off, (GtRelocKind)r->rels[i].kind, r->rels[i].sym, 0);
    }
    gt_obj_add_symbol(obj, name, GT_SYM_GLOBAL, 0, off, NULL);
}

static void add_io_imports(GtObject *obj, const GtAbi *abi) {
    if (abi->kind == GT_ABI_WIN32) {
        int ds = find_section(obj, ".data");
        uint32_t off;
        if (ds < 0) ds = (int)gt_obj_add_section(obj, ".data", GT_SEC_DATA, 8);
        off = gt_obj_reserve(obj, (uint32_t)ds, 8);
        gt_obj_add_symbol(obj, "__gt_written", GT_SYM_LOCAL, (uint32_t)ds, off, NULL);
    }
    if (abi->kind == GT_ABI_WIN64 || abi->kind == GT_ABI_WIN32) {
        if (!gt_obj_find_symbol(obj, "__imp_GetStdHandle")) {
            gt_obj_add_symbol(obj, "__imp_GetStdHandle", GT_SYM_IMPORT, 0, 0, "kernel32.dll");
        }
        if (!gt_obj_find_symbol(obj, "__imp_WriteFile")) {
            gt_obj_add_symbol(obj, "__imp_WriteFile", GT_SYM_IMPORT, 0, 0, "kernel32.dll");
        }
    }
}

/* C 后端只需底层 write；puts/puti/putf 由 C 运行时实现 */
void gt_rt_add_write(GtObject *obj, const GtAbi *abi) {
    Rt r;
    if (!obj || !abi || obj->nsections == 0) return;
    rt_init(&r, abi);
    emit_write(&r);
    finish_fn(&r, obj, "__gt_write");
    gt_buf_free(r.b);
    add_io_imports(obj, abi);
}

void gt_rt_add_puts(GtObject *obj, const GtAbi *abi) {
    Rt r;
    if (!obj || !abi || obj->nsections == 0) return;

    rt_init(&r, abi);
    emit_write(&r);
    finish_fn(&r, obj, "__gt_write");
    gt_buf_free(r.b);

    rt_init(&r, abi);
    emit_puts(&r);
    finish_fn(&r, obj, "__gt_puts");
    gt_buf_free(r.b);

    rt_init(&r, abi);
    emit_puti(&r);
    finish_fn(&r, obj, "__gt_puti");
    gt_buf_free(r.b);

    if (abi->kind == GT_ABI_WIN32) {
        int ds = find_section(obj, ".data");
        uint32_t off;
        if (ds < 0) ds = (int)gt_obj_add_section(obj, ".data", GT_SEC_DATA, 8);
        off = gt_obj_reserve(obj, (uint32_t)ds, 8);
        gt_obj_add_symbol(obj, "__gt_written", GT_SYM_LOCAL, (uint32_t)ds, off, NULL);
    }
    if (abi->kind == GT_ABI_WIN64 || abi->kind == GT_ABI_WIN32) {
        if (!gt_obj_find_symbol(obj, "__imp_GetStdHandle")) {
            gt_obj_add_symbol(obj, "__imp_GetStdHandle", GT_SYM_IMPORT, 0, 0, "kernel32.dll");
        }
        if (!gt_obj_find_symbol(obj, "__imp_WriteFile")) {
            gt_obj_add_symbol(obj, "__imp_WriteFile", GT_SYM_IMPORT, 0, 0, "kernel32.dll");
        }
    }
}

void gt_rt_add_floats(GtObject *obj, const GtAbi *abi) {
    Rt r;
    if (!obj || !abi || obj->nsections == 0) return;
    if (abi->bits != 64) return; /* 32 位目标由前端报错 */

#define RT_FN(name, code)                                                                              \
    do {                                                                                               \
        rt_init(&r, abi);                                                                              \
        code;                                                                                          \
        finish_fn(&r, obj, name);                                                                      \
        gt_buf_free(r.b);                                                                              \
    } while (0)

    RT_FN("__gt_f64_add", emit_fbin(&r, abi, 0, 0x58));
    RT_FN("__gt_f64_sub", emit_fbin(&r, abi, 0, 0x5C));
    RT_FN("__gt_f64_mul", emit_fbin(&r, abi, 0, 0x59));
    RT_FN("__gt_f64_div", emit_fbin(&r, abi, 0, 0x5E));
    RT_FN("__gt_f32_add", emit_fbin(&r, abi, 1, 0x58));
    RT_FN("__gt_f32_sub", emit_fbin(&r, abi, 1, 0x5C));
    RT_FN("__gt_f32_mul", emit_fbin(&r, abi, 1, 0x59));
    RT_FN("__gt_f32_div", emit_fbin(&r, abi, 1, 0x5E));
    RT_FN("__gt_f64_floordiv", emit_floordiv(&r, abi, 0));
    RT_FN("__gt_f32_floordiv", emit_floordiv(&r, abi, 1));

    RT_FN("__gt_f64_eq", emit_fcmp(&r, abi, 0, GT_CC_E, 0));
    RT_FN("__gt_f64_ne", emit_fcmp(&r, abi, 0, GT_CC_NE, 1));
    RT_FN("__gt_f64_lt", emit_fcmp(&r, abi, 0, GT_CC_B, 0));
    RT_FN("__gt_f64_le", emit_fcmp(&r, abi, 0, GT_CC_BE, 0));
    RT_FN("__gt_f64_gt", emit_fcmp(&r, abi, 0, GT_CC_A, 0));
    RT_FN("__gt_f64_ge", emit_fcmp(&r, abi, 0, GT_CC_AE, 0));
    RT_FN("__gt_f32_eq", emit_fcmp(&r, abi, 1, GT_CC_E, 0));
    RT_FN("__gt_f32_ne", emit_fcmp(&r, abi, 1, GT_CC_NE, 1));
    RT_FN("__gt_f32_lt", emit_fcmp(&r, abi, 1, GT_CC_B, 0));
    RT_FN("__gt_f32_le", emit_fcmp(&r, abi, 1, GT_CC_BE, 0));
    RT_FN("__gt_f32_gt", emit_fcmp(&r, abi, 1, GT_CC_A, 0));
    RT_FN("__gt_f32_ge", emit_fcmp(&r, abi, 1, GT_CC_AE, 0));

    RT_FN("__gt_i2f64", emit_conv(&r, abi, 0));
    RT_FN("__gt_i2f32", emit_conv(&r, abi, 1));
    RT_FN("__gt_f64_i", emit_conv(&r, abi, 2));
    RT_FN("__gt_f32_i", emit_conv(&r, abi, 3));
    RT_FN("__gt_f64_f32", emit_conv(&r, abi, 4));
    RT_FN("__gt_f32_f64", emit_conv(&r, abi, 5));
    RT_FN("__gt_f64_bool", emit_ftruth(&r, abi, 0));
    RT_FN("__gt_f32_bool", emit_ftruth(&r, abi, 1));

    RT_FN("__gt_putf64", emit_putf(&r, abi, 0));
    RT_FN("__gt_putf32", emit_putf(&r, abi, 1));
#undef RT_FN
}

#include "gt_x64.h"

static void emit_rex(GtBuf *b, GtX64Mode m, bool w, bool r, bool x, bool bb) {
    if (m != GT_X64_MODE_64) return;
    if (!w && !r && !x && !bb) return;
    gt_buf_u8(b, (uint8_t)(0x40 | (w ? 8 : 0) | (r ? 4 : 0) | (x ? 2 : 0) | (bb ? 1 : 0)));
}

static uint8_t modrm_reg(int reg_field, int rm) {
    return (uint8_t)(0xC0 | ((reg_field & 7) << 3) | (rm & 7));
}

static int scale_bits(int scale) {
    switch (scale) {
    case 1: return 0;
    case 2: return 1;
    case 4: return 2;
    case 8: return 3;
    default: return 0;
    }
}

static bool mem_rex_x(const GtMem *mem) {
    return mem->index >= 8;
}

static bool mem_rex_b(const GtMem *mem) {
    return !mem->rip && mem->base >= 8;
}

static void emit_mem(GtBuf *b, GtX64Mode m, int reg_field, const GtMem *mem) {
    int32_t base = mem->base;
    int32_t idx = mem->index;
    int mod = 0;
    int scale;
    GT_UNUSED(m);

    if (mem->rip) {
        gt_buf_u8(b, (uint8_t)(((reg_field & 7) << 3) | 0x05));
        gt_buf_u32(b, (uint32_t)mem->disp);
        return;
    }
    if (base < 0 && idx < 0) {
        /* 绝对地址 [disp32] */
        gt_buf_u8(b, (uint8_t)(((reg_field & 7) << 3) | 0x04));
        gt_buf_u8(b, 0x25);
        gt_buf_u32(b, (uint32_t)mem->disp);
        return;
    }
    if (base < 0) {
        /* 仅索引 [index*scale + disp32] */
        scale = scale_bits(mem->scale);
        gt_buf_u8(b, (uint8_t)(((reg_field & 7) << 3) | 0x04));
        gt_buf_u8(b, (uint8_t)((scale << 6) | ((idx & 7) << 3) | 0x05));
        gt_buf_u32(b, (uint32_t)mem->disp);
        return;
    }
    if (idx < 0) {
        bool base_needs_disp = ((base & 7) == 5); /* rbp/r13 */
        if (mem->disp == 0 && !base_needs_disp) mod = 0;
        else if (mem->disp >= -128 && mem->disp <= 127) mod = 1;
        else mod = 2;
        if ((base & 7) == 4) { /* rsp/r12 需要 SIB */
            gt_buf_u8(b, (uint8_t)((mod << 6) | ((reg_field & 7) << 3) | 0x04));
            gt_buf_u8(b, (uint8_t)((0 << 6) | (0x04 << 3) | (base & 7)));
        } else {
            gt_buf_u8(b, (uint8_t)((mod << 6) | ((reg_field & 7) << 3) | (base & 7)));
        }
    } else {
        scale = scale_bits(mem->scale);
        if (mem->disp == 0 && (base & 7) != 5) mod = 0;
        else if (mem->disp >= -128 && mem->disp <= 127) mod = 1;
        else mod = 2;
        gt_buf_u8(b, (uint8_t)((mod << 6) | ((reg_field & 7) << 3) | 0x04));
        gt_buf_u8(b, (uint8_t)((scale << 6) | ((idx & 7) << 3) | (base & 7)));
    }
    if (mod == 1) {
        gt_buf_u8(b, (uint8_t)(int8_t)mem->disp);
    } else if (mod == 2) {
        gt_buf_u32(b, (uint32_t)mem->disp);
    }
}

void gt_x64_mov_rr(GtBuf *b, GtX64Mode m, int dst, int src) {
    /* 89 /r = MOV r/m, r：reg 字段是源，r/m 是目的 */
    emit_rex(b, m, m == GT_X64_MODE_64, src >= 8, false, dst >= 8);
    gt_buf_u8(b, 0x89);
    gt_buf_u8(b, modrm_reg(src, dst));
}

void gt_x64_mov_ri(GtBuf *b, GtX64Mode m, int dst, uint64_t imm) {
    if (m == GT_X64_MODE_64) {
        emit_rex(b, m, true, false, false, dst >= 8);
        gt_buf_u8(b, (uint8_t)(0xB8 | (dst & 7)));
        gt_buf_u64(b, imm);
    } else {
        gt_buf_u8(b, (uint8_t)(0xB8 | (dst & 7)));
        gt_buf_u32(b, (uint32_t)imm);
    }
}

void gt_x64_mov_r_m(GtBuf *b, GtX64Mode m, int dst, const GtMem *mem, int size) {
    bool w = (size == 8) && (m == GT_X64_MODE_64);
    if (size == 2) gt_buf_u8(b, 0x66);
    emit_rex(b, m, w, dst >= 8, mem_rex_x(mem), mem_rex_b(mem));
    gt_buf_u8(b, size == 1 ? 0x8A : 0x8B);
    emit_mem(b, m, dst, mem);
}

void gt_x64_mov_m_r(GtBuf *b, GtX64Mode m, const GtMem *mem, int src, int size) {
    bool w = (size == 8) && (m == GT_X64_MODE_64);
    if (size == 2) gt_buf_u8(b, 0x66);
    emit_rex(b, m, w, src >= 8, mem_rex_x(mem), mem_rex_b(mem));
    gt_buf_u8(b, size == 1 ? 0x88 : 0x89);
    emit_mem(b, m, src, mem);
}

void gt_x64_mov_m_imm32(GtBuf *b, GtX64Mode m, const GtMem *mem, int32_t imm, int size) {
    bool w = (size == 8) && (m == GT_X64_MODE_64);
    if (size == 2) gt_buf_u8(b, 0x66);
    emit_rex(b, m, w, false, mem_rex_x(mem), mem_rex_b(mem));
    gt_buf_u8(b, 0xC7);
    emit_mem(b, m, 0, mem);
    gt_buf_u32(b, (uint32_t)imm);
}

void gt_x64_call_mem(GtBuf *b, GtX64Mode m, const GtMem *mem) {
    emit_rex(b, m, false, false, mem_rex_x(mem), mem_rex_b(mem));
    gt_buf_u8(b, 0xFF);
    emit_mem(b, m, 2, mem);
}

void gt_x64_jmp_mem(GtBuf *b, GtX64Mode m, const GtMem *mem) {
    emit_rex(b, m, false, false, mem_rex_x(mem), mem_rex_b(mem));
    gt_buf_u8(b, 0xFF);
    emit_mem(b, m, 4, mem);
}

static uint8_t alu_rm_r_opcode(GtAluOp op) {
    switch (op) {
    case GT_ALU_ADD: return 0x01;
    case GT_ALU_OR: return 0x09;
    case GT_ALU_AND: return 0x21;
    case GT_ALU_SUB: return 0x29;
    case GT_ALU_XOR: return 0x31;
    case GT_ALU_CMP: return 0x39;
    default: return 0x01;
    }
}

static uint8_t alu_digit(GtAluOp op) {
    switch (op) {
    case GT_ALU_ADD: return 0;
    case GT_ALU_OR: return 1;
    case GT_ALU_AND: return 4;
    case GT_ALU_SUB: return 5;
    case GT_ALU_XOR: return 6;
    case GT_ALU_CMP: return 7;
    default: return 0;
    }
}

void gt_x64_alu_rr(GtBuf *b, GtX64Mode m, GtAluOp op, int dst, int src) {
    /* 01/09/... /r：reg 字段是源，r/m 是目的 */
    emit_rex(b, m, m == GT_X64_MODE_64, src >= 8, false, dst >= 8);
    gt_buf_u8(b, alu_rm_r_opcode(op));
    gt_buf_u8(b, modrm_reg(src, dst));
}

void gt_x64_alu_ri(GtBuf *b, GtX64Mode m, GtAluOp op, int dst, int32_t imm) {
    emit_rex(b, m, m == GT_X64_MODE_64, false, false, dst >= 8);
    gt_buf_u8(b, 0x81);
    gt_buf_u8(b, modrm_reg(alu_digit(op), dst));
    gt_buf_u32(b, (uint32_t)imm);
}

void gt_x64_test_rr(GtBuf *b, GtX64Mode m, int a, int c) {
    emit_rex(b, m, m == GT_X64_MODE_64, c >= 8, false, a >= 8);
    gt_buf_u8(b, 0x85);
    gt_buf_u8(b, modrm_reg(c, a));
}

void gt_x64_test_ri(GtBuf *b, GtX64Mode m, int reg, int32_t imm) {
    emit_rex(b, m, m == GT_X64_MODE_64, false, false, reg >= 8);
    gt_buf_u8(b, 0xF7);
    gt_buf_u8(b, modrm_reg(0, reg));
    gt_buf_u32(b, (uint32_t)imm);
}

void gt_x64_lea(GtBuf *b, GtX64Mode m, int dst, const GtMem *mem) {
    emit_rex(b, m, m == GT_X64_MODE_64, dst >= 8, mem_rex_x(mem), mem_rex_b(mem));
    gt_buf_u8(b, 0x8D);
    emit_mem(b, m, dst, mem);
}

void gt_x64_push(GtBuf *b, GtX64Mode m, int reg) {
    emit_rex(b, m, false, false, false, reg >= 8);
    gt_buf_u8(b, (uint8_t)(0x50 | (reg & 7)));
}

void gt_x64_pop(GtBuf *b, GtX64Mode m, int reg) {
    emit_rex(b, m, false, false, false, reg >= 8);
    gt_buf_u8(b, (uint8_t)(0x58 | (reg & 7)));
}

void gt_x64_push_imm(GtBuf *b, int32_t imm) {
    gt_buf_u8(b, 0x68);
    gt_buf_u32(b, (uint32_t)imm);
}

void gt_x64_push_mem(GtBuf *b, GtX64Mode m, const GtMem *mem) {
    emit_rex(b, m, false, false, mem_rex_x(mem), mem_rex_b(mem));
    gt_buf_u8(b, 0xFF);
    emit_mem(b, m, 6, mem);
}

void gt_x64_int80(GtBuf *b) {
    gt_buf_u8(b, 0xCD);
    gt_buf_u8(b, 0x80);
}

void gt_x64_ret(GtBuf *b) {
    gt_buf_u8(b, 0xC3);
}

void gt_x64_ret_imm(GtBuf *b, uint16_t imm) {
    gt_buf_u8(b, 0xC2);
    gt_buf_u16(b, imm);
}

void gt_x64_nop(GtBuf *b) {
    gt_buf_u8(b, 0x90);
}

void gt_x64_syscall(GtBuf *b) {
    gt_buf_u8(b, 0x0F);
    gt_buf_u8(b, 0x05);
}

void gt_x64_jmp_rel32(GtBuf *b, int32_t rel) {
    gt_buf_u8(b, 0xE9);
    gt_buf_u32(b, (uint32_t)rel);
}

void gt_x64_jcc_rel32(GtBuf *b, GtCond cond, int32_t rel) {
    gt_buf_u8(b, 0x0F);
    gt_buf_u8(b, (uint8_t)(0x80 | (cond & 0xF)));
    gt_buf_u32(b, (uint32_t)rel);
}

void gt_x64_call_rel32(GtBuf *b, int32_t rel) {
    gt_buf_u8(b, 0xE8);
    gt_buf_u32(b, (uint32_t)rel);
}

void gt_x64_movzx(GtBuf *b, GtX64Mode m, int dst, int src, int src_size) {
    emit_rex(b, m, m == GT_X64_MODE_64, dst >= 8, false, src >= 8);
    gt_buf_u8(b, 0x0F);
    gt_buf_u8(b, (uint8_t)(src_size == 1 ? 0xB6 : 0xB7));
    gt_buf_u8(b, modrm_reg(dst, src));
}

void gt_x64_movzx_r_m(GtBuf *b, GtX64Mode m, int dst, const GtMem *mem, int src_size) {
    emit_rex(b, m, m == GT_X64_MODE_64, dst >= 8, mem_rex_x(mem), mem_rex_b(mem));
    gt_buf_u8(b, 0x0F);
    gt_buf_u8(b, (uint8_t)(src_size == 1 ? 0xB6 : 0xB7));
    emit_mem(b, m, dst, mem);
}

void gt_x64_movsx(GtBuf *b, GtX64Mode m, int dst, int src, int src_size) {
    emit_rex(b, m, m == GT_X64_MODE_64, dst >= 8, false, src >= 8);
    gt_buf_u8(b, 0x0F);
    gt_buf_u8(b, (uint8_t)(src_size == 1 ? 0xBE : 0xBF));
    gt_buf_u8(b, modrm_reg(dst, src));
}

void gt_x64_imul_rr(GtBuf *b, GtX64Mode m, int dst, int src) {
    emit_rex(b, m, m == GT_X64_MODE_64, dst >= 8, false, src >= 8);
    gt_buf_u8(b, 0x0F);
    gt_buf_u8(b, 0xAF);
    gt_buf_u8(b, modrm_reg(dst, src));
}

void gt_x64_imul_ri(GtBuf *b, GtX64Mode m, int dst, int src, int32_t imm) {
    emit_rex(b, m, m == GT_X64_MODE_64, dst >= 8, false, src >= 8);
    gt_buf_u8(b, 0x69);
    gt_buf_u8(b, modrm_reg(dst, src));
    gt_buf_u32(b, (uint32_t)imm);
}

void gt_x64_idiv(GtBuf *b, GtX64Mode m, int reg) {
    emit_rex(b, m, m == GT_X64_MODE_64, false, false, reg >= 8);
    gt_buf_u8(b, 0xF7);
    gt_buf_u8(b, modrm_reg(7, reg));
}

void gt_x64_idiv_m(GtBuf *b, GtX64Mode m, const GtMem *mem) {
    emit_rex(b, m, m == GT_X64_MODE_64, false, mem_rex_x(mem), mem_rex_b(mem));
    gt_buf_u8(b, 0xF7);
    emit_mem(b, m, 7, mem);
}

void gt_x64_neg(GtBuf *b, GtX64Mode m, int reg) {
    emit_rex(b, m, m == GT_X64_MODE_64, false, false, reg >= 8);
    gt_buf_u8(b, 0xF7);
    gt_buf_u8(b, modrm_reg(3, reg));
}

void gt_x64_not(GtBuf *b, GtX64Mode m, int reg) {
    emit_rex(b, m, m == GT_X64_MODE_64, false, false, reg >= 8);
    gt_buf_u8(b, 0xF7);
    gt_buf_u8(b, modrm_reg(2, reg));
}

void gt_x64_cqo(GtBuf *b, GtX64Mode m) {
    if (m == GT_X64_MODE_64) gt_buf_u8(b, 0x48);
    gt_buf_u8(b, 0x99);
}

static uint8_t shift_digit(GtShiftOp op) {
    switch (op) {
    case GT_SHIFT_SHL: return 4;
    case GT_SHIFT_SHR: return 5;
    case GT_SHIFT_SAR: return 7;
    default: return 4;
    }
}

void gt_x64_shift_imm(GtBuf *b, GtX64Mode m, GtShiftOp op, int reg, uint8_t imm) {
    emit_rex(b, m, m == GT_X64_MODE_64, false, false, reg >= 8);
    gt_buf_u8(b, 0xC1);
    gt_buf_u8(b, modrm_reg(shift_digit(op), reg));
    gt_buf_u8(b, imm);
}

void gt_x64_shift_cl(GtBuf *b, GtX64Mode m, GtShiftOp op, int reg) {
    emit_rex(b, m, m == GT_X64_MODE_64, false, false, reg >= 8);
    gt_buf_u8(b, 0xD3);
    gt_buf_u8(b, modrm_reg(shift_digit(op), reg));
}

/* ---------------- SSE2 ---------------- */

static void sse_rex(GtBuf *b, GtX64Mode m, bool w, bool r, bool bb) {
    if (m != GT_X64_MODE_64) return;
    if (r || bb || w) {
        gt_buf_u8(b, (uint8_t)(0x40 | (w ? 8 : 0) | (r ? 4 : 0) | (bb ? 1 : 0)));
    }
}

void gt_x64_movq_xmm_r(GtBuf *b, int xmm, int reg) {
    gt_buf_u8(b, 0x66);
    sse_rex(b, GT_X64_MODE_64, true, xmm >= 8, reg >= 8);
    gt_buf_u8(b, 0x0F);
    gt_buf_u8(b, 0x6E);
    gt_buf_u8(b, modrm_reg(xmm, reg));
}

void gt_x64_movq_r_xmm(GtBuf *b, int xmm, int reg) {
    gt_buf_u8(b, 0x66);
    sse_rex(b, GT_X64_MODE_64, true, xmm >= 8, reg >= 8);
    gt_buf_u8(b, 0x0F);
    gt_buf_u8(b, 0x7E);
    gt_buf_u8(b, modrm_reg(xmm, reg));
}

void gt_x64_movd_xmm_r(GtBuf *b, int xmm, int reg) {
    gt_buf_u8(b, 0x66);
    sse_rex(b, GT_X64_MODE_64, false, xmm >= 8, reg >= 8);
    gt_buf_u8(b, 0x0F);
    gt_buf_u8(b, 0x6E);
    gt_buf_u8(b, modrm_reg(xmm, reg));
}

void gt_x64_movd_r_xmm(GtBuf *b, int xmm, int reg) {
    gt_buf_u8(b, 0x66);
    sse_rex(b, GT_X64_MODE_64, false, xmm >= 8, reg >= 8);
    gt_buf_u8(b, 0x0F);
    gt_buf_u8(b, 0x7E);
    gt_buf_u8(b, modrm_reg(xmm, reg));
}

void gt_x64_sse_binop(GtBuf *b, uint8_t prefix, uint8_t opcode, int dst, int src) {
    gt_buf_u8(b, prefix);
    sse_rex(b, GT_X64_MODE_64, false, dst >= 8, src >= 8);
    gt_buf_u8(b, 0x0F);
    gt_buf_u8(b, opcode);
    gt_buf_u8(b, modrm_reg(dst, src));
}

void gt_x64_addsd(GtBuf *b, int dst, int src) { gt_x64_sse_binop(b, 0xF2, 0x58, dst, src); }
void gt_x64_subsd(GtBuf *b, int dst, int src) { gt_x64_sse_binop(b, 0xF2, 0x5C, dst, src); }
void gt_x64_mulsd(GtBuf *b, int dst, int src) { gt_x64_sse_binop(b, 0xF2, 0x59, dst, src); }
void gt_x64_divsd(GtBuf *b, int dst, int src) { gt_x64_sse_binop(b, 0xF2, 0x5E, dst, src); }
void gt_x64_addss(GtBuf *b, int dst, int src) { gt_x64_sse_binop(b, 0xF3, 0x58, dst, src); }
void gt_x64_subss(GtBuf *b, int dst, int src) { gt_x64_sse_binop(b, 0xF3, 0x5C, dst, src); }
void gt_x64_mulss(GtBuf *b, int dst, int src) { gt_x64_sse_binop(b, 0xF3, 0x59, dst, src); }
void gt_x64_divss(GtBuf *b, int dst, int src) { gt_x64_sse_binop(b, 0xF3, 0x5E, dst, src); }

void gt_x64_ucomisd(GtBuf *b, int a, int c) {
    gt_buf_u8(b, 0x66);
    sse_rex(b, GT_X64_MODE_64, false, a >= 8, c >= 8);
    gt_buf_u8(b, 0x0F);
    gt_buf_u8(b, 0x2E);
    gt_buf_u8(b, modrm_reg(a, c));
}

void gt_x64_ucomiss(GtBuf *b, int a, int c) {
    sse_rex(b, GT_X64_MODE_64, false, a >= 8, c >= 8);
    gt_buf_u8(b, 0x0F);
    gt_buf_u8(b, 0x2E);
    gt_buf_u8(b, modrm_reg(a, c));
}

void gt_x64_cvtsi2sd(GtBuf *b, GtX64Mode m, int xmm, int reg) {
    gt_buf_u8(b, 0xF2);
    sse_rex(b, m, m == GT_X64_MODE_64, xmm >= 8, reg >= 8);
    gt_buf_u8(b, 0x0F);
    gt_buf_u8(b, 0x2A);
    gt_buf_u8(b, modrm_reg(xmm, reg));
}

void gt_x64_cvtsi2ss(GtBuf *b, GtX64Mode m, int xmm, int reg) {
    gt_buf_u8(b, 0xF3);
    sse_rex(b, m, m == GT_X64_MODE_64, xmm >= 8, reg >= 8);
    gt_buf_u8(b, 0x0F);
    gt_buf_u8(b, 0x2A);
    gt_buf_u8(b, modrm_reg(xmm, reg));
}

void gt_x64_cvttsd2si(GtBuf *b, GtX64Mode m, int reg, int xmm) {
    gt_buf_u8(b, 0xF2);
    sse_rex(b, m, m == GT_X64_MODE_64, reg >= 8, xmm >= 8);
    gt_buf_u8(b, 0x0F);
    gt_buf_u8(b, 0x2C);
    gt_buf_u8(b, modrm_reg(reg, xmm));
}

void gt_x64_cvttss2si(GtBuf *b, GtX64Mode m, int reg, int xmm) {
    gt_buf_u8(b, 0xF3);
    sse_rex(b, m, m == GT_X64_MODE_64, reg >= 8, xmm >= 8);
    gt_buf_u8(b, 0x0F);
    gt_buf_u8(b, 0x2C);
    gt_buf_u8(b, modrm_reg(reg, xmm));
}

void gt_x64_cvtsd2ss(GtBuf *b, int dst, int src) { gt_x64_sse_binop(b, 0xF2, 0x5A, dst, src); }
void gt_x64_cvtss2sd(GtBuf *b, int dst, int src) { gt_x64_sse_binop(b, 0xF3, 0x5A, dst, src); }

void gt_x64_setcc(GtBuf *b, GtCond cond, int reg) {
    emit_rex(b, GT_X64_MODE_64, false, false, false, reg >= 8);
    gt_buf_u8(b, 0x0F);
    gt_buf_u8(b, (uint8_t)(0x90 | (cond & 0xF)));
    gt_buf_u8(b, modrm_reg(0, reg));
}

void gt_x64_cmovcc(GtBuf *b, GtX64Mode m, GtCond cond, int dst, int src) {
    emit_rex(b, m, m == GT_X64_MODE_64, dst >= 8, false, src >= 8);
    gt_buf_u8(b, 0x0F);
    gt_buf_u8(b, (uint8_t)(0x40 | (cond & 0xF)));
    gt_buf_u8(b, modrm_reg(dst, src));
}

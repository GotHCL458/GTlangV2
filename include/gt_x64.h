#ifndef GT_X64_H
#define GT_X64_H

#include "gt_common.h"

typedef enum GtX64Mode { GT_X64_MODE_64 = 0, GT_X64_MODE_32 = 1 } GtX64Mode;

typedef enum GtReg {
    GT_RAX = 0,
    GT_RCX,
    GT_RDX,
    GT_RBX,
    GT_RSP,
    GT_RBP,
    GT_RSI,
    GT_RDI,
    GT_R8,
    GT_R9,
    GT_R10,
    GT_R11,
    GT_R12,
    GT_R13,
    GT_R14,
    GT_R15
} GtReg;

typedef enum GtCond {
    GT_CC_O = 0,
    GT_CC_NO = 1,
    GT_CC_B = 2,
    GT_CC_AE = 3,
    GT_CC_E = 4,
    GT_CC_NE = 5,
    GT_CC_BE = 6,
    GT_CC_A = 7,
    GT_CC_S = 8,
    GT_CC_NS = 9,
    GT_CC_P = 10,
    GT_CC_NP = 11,
    GT_CC_L = 12,
    GT_CC_GE = 13,
    GT_CC_LE = 14,
    GT_CC_G = 15
} GtCond;

typedef enum GtAluOp {
    GT_ALU_ADD = 0,
    GT_ALU_OR,
    GT_ALU_AND,
    GT_ALU_SUB,
    GT_ALU_XOR,
    GT_ALU_CMP
} GtAluOp;

typedef enum GtShiftOp { GT_SHIFT_SHL = 0, GT_SHIFT_SHR, GT_SHIFT_SAR } GtShiftOp;

typedef struct GtMem {
    int32_t base;  /* -1 = 无基址 */
    int32_t index; /* -1 = 无索引 */
    int32_t scale; /* 1/2/4/8 */
    int32_t disp;
    bool rip;
} GtMem;

void gt_x64_mov_rr(GtBuf *b, GtX64Mode m, int dst, int src);
void gt_x64_mov_ri(GtBuf *b, GtX64Mode m, int dst, uint64_t imm);
void gt_x64_mov_r_m(GtBuf *b, GtX64Mode m, int dst, const GtMem *mem, int size);
void gt_x64_mov_m_r(GtBuf *b, GtX64Mode m, const GtMem *mem, int src, int size);
void gt_x64_mov_m_imm32(GtBuf *b, GtX64Mode m, const GtMem *mem, int32_t imm, int size);
void gt_x64_call_mem(GtBuf *b, GtX64Mode m, const GtMem *mem);
void gt_x64_jmp_mem(GtBuf *b, GtX64Mode m, const GtMem *mem);
void gt_x64_alu_rr(GtBuf *b, GtX64Mode m, GtAluOp op, int dst, int src);
void gt_x64_alu_ri(GtBuf *b, GtX64Mode m, GtAluOp op, int dst, int32_t imm);
void gt_x64_test_rr(GtBuf *b, GtX64Mode m, int a, int c);
void gt_x64_test_ri(GtBuf *b, GtX64Mode m, int reg, int32_t imm);
void gt_x64_lea(GtBuf *b, GtX64Mode m, int dst, const GtMem *mem);
void gt_x64_push(GtBuf *b, GtX64Mode m, int reg);
void gt_x64_pop(GtBuf *b, GtX64Mode m, int reg);
void gt_x64_push_imm(GtBuf *b, int32_t imm);
void gt_x64_push_mem(GtBuf *b, GtX64Mode m, const GtMem *mem);
void gt_x64_ret(GtBuf *b);
void gt_x64_ret_imm(GtBuf *b, uint16_t imm);
void gt_x64_nop(GtBuf *b);
void gt_x64_syscall(GtBuf *b);
void gt_x64_int80(GtBuf *b); /* i386：int 0x80 */
void gt_x64_jmp_rel32(GtBuf *b, int32_t rel);
void gt_x64_jcc_rel32(GtBuf *b, GtCond cond, int32_t rel);
void gt_x64_call_rel32(GtBuf *b, int32_t rel);
void gt_x64_movzx(GtBuf *b, GtX64Mode m, int dst, int src, int src_size);
void gt_x64_movzx_r_m(GtBuf *b, GtX64Mode m, int dst, const GtMem *mem, int src_size);
void gt_x64_movsx(GtBuf *b, GtX64Mode m, int dst, int src, int src_size);
void gt_x64_imul_rr(GtBuf *b, GtX64Mode m, int dst, int src);
void gt_x64_imul_ri(GtBuf *b, GtX64Mode m, int dst, int src, int32_t imm);
void gt_x64_idiv(GtBuf *b, GtX64Mode m, int reg);
void gt_x64_idiv_m(GtBuf *b, GtX64Mode m, const GtMem *mem);
void gt_x64_neg(GtBuf *b, GtX64Mode m, int reg);
void gt_x64_not(GtBuf *b, GtX64Mode m, int reg);
void gt_x64_cqo(GtBuf *b, GtX64Mode m);
void gt_x64_shift_imm(GtBuf *b, GtX64Mode m, GtShiftOp op, int reg, uint8_t imm);
void gt_x64_shift_cl(GtBuf *b, GtX64Mode m, GtShiftOp op, int reg);
void gt_x64_setcc(GtBuf *b, GtCond cond, int reg);
void gt_x64_cmovcc(GtBuf *b, GtX64Mode m, GtCond cond, int dst, int src);

/* SSE2：浮点表示与运算（xmm 编号 0-7；GPR 可扩展） */
void gt_x64_movq_xmm_r(GtBuf *b, int xmm, int reg);
void gt_x64_movq_r_xmm(GtBuf *b, int xmm, int reg);
void gt_x64_movd_xmm_r(GtBuf *b, int xmm, int reg);
void gt_x64_movd_r_xmm(GtBuf *b, int xmm, int reg);
void gt_x64_sse_binop(GtBuf *b, uint8_t prefix, uint8_t opcode, int dst, int src);
void gt_x64_addsd(GtBuf *b, int dst, int src);
void gt_x64_subsd(GtBuf *b, int dst, int src);
void gt_x64_mulsd(GtBuf *b, int dst, int src);
void gt_x64_divsd(GtBuf *b, int dst, int src);
void gt_x64_addss(GtBuf *b, int dst, int src);
void gt_x64_subss(GtBuf *b, int dst, int src);
void gt_x64_mulss(GtBuf *b, int dst, int src);
void gt_x64_divss(GtBuf *b, int dst, int src);
void gt_x64_ucomisd(GtBuf *b, int a, int c);
void gt_x64_ucomiss(GtBuf *b, int a, int c);
void gt_x64_cvtsi2sd(GtBuf *b, GtX64Mode m, int xmm, int reg);
void gt_x64_cvtsi2ss(GtBuf *b, GtX64Mode m, int xmm, int reg);
void gt_x64_cvttsd2si(GtBuf *b, GtX64Mode m, int reg, int xmm);
void gt_x64_cvttss2si(GtBuf *b, GtX64Mode m, int reg, int xmm);
void gt_x64_cvtsd2ss(GtBuf *b, int dst, int src);
void gt_x64_cvtss2sd(GtBuf *b, int dst, int src);

/* 反汇编：仅覆盖编码器支持的形态；返回消耗字节数，0 表示无法识别 */
size_t gt_x64_disasm(const uint8_t *code, size_t len, GtX64Mode mode, char *out, size_t cap);

/* 预编码机器码桩：只能用编码器同样支持的指令形态 */
typedef struct GtStub {
    const char *name;
    const uint8_t *bytes;
    uint32_t len;
    uint8_t bits; /* 32/64 */
    const char *note;
} GtStub;

const GtStub *gt_stub_table(uint32_t *count);

#endif /* GT_X64_H */

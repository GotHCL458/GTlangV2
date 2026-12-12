#ifndef GT_IR_H
#define GT_IR_H

#include "gt_common.h"

/* LIR 指令集（B0/B1 阶段） */
typedef enum GtOp {
    GT_OP_NOP = 0,
    GT_OP_MOV,
    GT_OP_ADD,
    GT_OP_SUB,
    GT_OP_MUL,
    GT_OP_DIV,
    GT_OP_MOD,
    GT_OP_AND,
    GT_OP_OR,
    GT_OP_XOR,
    GT_OP_NOT,
    GT_OP_NEG,
    GT_OP_SHL,
    GT_OP_SHR,
    GT_OP_SAR,
    GT_OP_CMP,
    GT_OP_TEST,
    GT_OP_LEA,
    GT_OP_LOAD,
    GT_OP_STORE,
    GT_OP_JMP,
    GT_OP_JCC,
    GT_OP_CALL,
    GT_OP_RET,
    GT_OP_SAFEPOINT,
    GT_OP_TRAP,
    GT_OP_ARG,  /* ops[0]=目标 vreg，ops[1]=参数序号（imm），从 ABI 入参位置读入 */
    GT_OP_ADDR, /* ops[0]=目标 vreg，ops[1]=符号：取符号地址（用于字符串字面量等） */
    GT_OP_CALLI, /* 间接调用：ops[0]=dst，ops[1]=函数指针，ops[2]=环境，ops[3..]=实参 */
    GT_OP_ASM,   /* 内联汇编块：ops[0]=dst，ops[1]=符号（asm 源文本，经 NASM 汇编为机器码） */
    GT_OP__COUNT
} GtOp;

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

typedef enum GtOperandKind {
    GT_OK_NONE = 0,
    GT_OK_VREG,
    GT_OK_IMM,
    GT_OK_MEM,
    GT_OK_LABEL,
    GT_OK_SYM
} GtOperandKind;

typedef struct GtOperand {
    uint8_t kind;
    uint8_t size; /* 1/2/4/8，0=未指定 */
    int32_t id;   /* VREG: 虚拟寄存器编号；MEM: base */
    int32_t index;
    int32_t scale;
    int32_t disp;
    int64_t imm;
    const char *sym;
} GtOperand;

typedef struct GtInst {
    uint8_t op;
    uint8_t nops;
    GtOperand ops[8]; /* 调用最多 6 个实参 + 目标 + 符号 */
    int32_t next;
} GtInst;

typedef struct GtBlock {
    uint32_t id;
    int32_t first;
    int32_t last;
    uint8_t nsucc;
    int32_t succ[2];
    int32_t safepoint_id;
} GtBlock;

typedef struct GtStackMap {
    uint32_t pc_off;
    uint16_t frame_size;
    uint16_t nslots;
    uint64_t *slots;
} GtStackMap;

typedef struct GtFunc {
    const char *name;
    uint8_t bits;
    uint32_t nparams;
    uint32_t nblocks;
    uint32_t blocks_cap;
    GtBlock *blocks;
    uint32_t ninsts;
    uint32_t insts_cap;
    GtInst *insts;
    uint32_t frame_size;
    uint32_t nspill;
    uint32_t vreg_count;
    uint32_t nmaps;
    GtStackMap *maps;
    /* 符号名驻留池：LIR 操作数里的 sym 指向这里，随函数一起释放 */
    char **syms;
    uint32_t nsyms;
    uint32_t syms_cap;
} GtFunc;

GtFunc *gt_func_new(const char *name, uint8_t bits);
void gt_func_free(GtFunc *f);
const char *gt_func_intern(GtFunc *f, const char *sym); /* 稳定化符号名（随函数释放） */
uint32_t gt_block_new(GtFunc *f);
uint32_t gt_inst_new(GtFunc *f, uint32_t block, GtOp op, const GtOperand *ops, uint32_t nops);

GtOperand gt_op_none(void);
GtOperand gt_op_vreg(int32_t id, uint8_t size);
GtOperand gt_op_imm(int64_t v, uint8_t size);
GtOperand gt_op_label(uint32_t label);
GtOperand gt_op_mem(int32_t base, int32_t index, int32_t scale, int32_t disp, uint8_t size);
GtOperand gt_op_sym(const char *name, uint8_t size);

const char *gt_op_name(GtOp op);
bool gt_op_is_terminator(GtOp op);
bool gt_op_defines_first(GtOp op);

typedef enum GtVerifyCode {
    GT_VERIFY_OK = 0,
    GT_VERIFY_BAD_LABEL,
    GT_VERIFY_USE_BEFORE_DEF,
    GT_VERIFY_NO_TERMINATOR,
    GT_VERIFY_INST_AFTER_TERMINATOR,
    GT_VERIFY_CALL_WITHOUT_SAFEPOINT,
    GT_VERIFY_FRAME_UNALIGNED,
    GT_VERIFY_BAD_OPERAND,
    GT_VERIFY_TOO_MANY_OPERANDS
} GtVerifyCode;

typedef struct GtVerifyError {
    GtVerifyCode code;
    uint32_t block;
    uint32_t inst;
    char msg[160];
} GtVerifyError;

bool gt_ir_verify(const GtFunc *f, GtVerifyError *err);
const char *gt_verify_code_name(GtVerifyCode code);
void gt_ir_dump(const GtFunc *f, FILE *out);

/* 优化：块内常量折叠 + 死指令删除；返回被改写的指令数 */
uint32_t gt_lir_opt(GtFunc *f);

#endif /* GT_IR_H */

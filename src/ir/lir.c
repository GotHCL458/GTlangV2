#include "gt_ir.h"

#include <stdarg.h>

static const char *const k_op_names[GT_OP__COUNT] = {
    "nop",   "mov",  "add", "sub",  "mul",   "div",  "mod", "and", "or", "xor", "not", "neg", "shl",
    "shr",   "sar",  "cmp", "test", "lea",   "load", "store", "jmp", "jcc", "call", "ret", "safepoint",
    "trap",  "arg",  "addr", "calli", "asm",
};

const char *gt_op_name(GtOp op) {
    if ((unsigned)op >= GT_OP__COUNT) return "?";
    return k_op_names[op];
}

bool gt_op_is_terminator(GtOp op) {
    return op == GT_OP_JMP || op == GT_OP_JCC || op == GT_OP_RET || op == GT_OP_TRAP;
}

bool gt_op_defines_first(GtOp op) {
    switch (op) {
    case GT_OP_MOV:
    case GT_OP_ADD:
    case GT_OP_SUB:
    case GT_OP_MUL:
    case GT_OP_DIV:
    case GT_OP_MOD:
    case GT_OP_AND:
    case GT_OP_OR:
    case GT_OP_XOR:
    case GT_OP_NOT:
    case GT_OP_NEG:
    case GT_OP_SHL:
    case GT_OP_SHR:
    case GT_OP_SAR:
    case GT_OP_LEA:
    case GT_OP_LOAD:
    case GT_OP_CALL:
    case GT_OP_CALLI:
    case GT_OP_ASM:
    case GT_OP_ARG:
    case GT_OP_ADDR:
        return true;
    default:
        return false;
    }
}

GtOperand gt_op_none(void) {
    GtOperand o;
    memset(&o, 0, sizeof(o));
    o.kind = GT_OK_NONE;
    return o;
}

GtOperand gt_op_vreg(int32_t id, uint8_t size) {
    GtOperand o = gt_op_none();
    o.kind = GT_OK_VREG;
    o.size = size;
    o.id = id;
    return o;
}

GtOperand gt_op_imm(int64_t v, uint8_t size) {
    GtOperand o = gt_op_none();
    o.kind = GT_OK_IMM;
    o.size = size;
    o.imm = v;
    return o;
}

GtOperand gt_op_label(uint32_t label) {
    GtOperand o = gt_op_none();
    o.kind = GT_OK_LABEL;
    o.id = (int32_t)label;
    return o;
}

GtOperand gt_op_mem(int32_t base, int32_t index, int32_t scale, int32_t disp, uint8_t size) {
    GtOperand o = gt_op_none();
    o.kind = GT_OK_MEM;
    o.size = size;
    o.id = base;
    o.index = index;
    o.scale = scale;
    o.disp = disp;
    return o;
}

GtOperand gt_op_sym(const char *name, uint8_t size) {
    GtOperand o = gt_op_none();
    o.kind = GT_OK_SYM;
    o.size = size;
    o.sym = name;
    return o;
}

GtFunc *gt_func_new(const char *name, uint8_t bits) {
    GtFunc *f = (GtFunc *)gt_xcalloc(1, sizeof(GtFunc));
    f->name = gt_xstrdup(name ? name : "<anonymous>");
    f->bits = bits ? bits : 64;
    f->frame_size = 0;
    return f;
}

void gt_func_free(GtFunc *f) {
    uint32_t i;
    if (!f) return;
    for (i = 0; i < f->nmaps; i++) free(f->maps[i].slots);
    free(f->maps);
    for (i = 0; i < f->nsyms; i++) free(f->syms[i]);
    free(f->syms);
    free((void *)f->name);
    free(f->blocks);
    free(f->insts);
    free(f);
}

const char *gt_func_intern(GtFunc *f, const char *sym) {
    uint32_t i;
    if (!f || !sym) return "";
    for (i = 0; i < f->nsyms; i++) {
        if (strcmp(f->syms[i], sym) == 0) return f->syms[i];
    }
    if (f->nsyms == f->syms_cap) {
        f->syms_cap = f->syms_cap ? f->syms_cap * 2 : 4;
        f->syms = (char **)gt_xrealloc(f->syms, f->syms_cap * sizeof(char *));
    }
    f->syms[f->nsyms] = gt_xstrdup(sym);
    return f->syms[f->nsyms++];
}

uint32_t gt_block_new(GtFunc *f) {
    if (f->nblocks == f->blocks_cap) {
        f->blocks_cap = f->blocks_cap ? f->blocks_cap * 2 : 8;
        f->blocks = (GtBlock *)gt_xrealloc(f->blocks, f->blocks_cap * sizeof(GtBlock));
    }
    {
        GtBlock *b = &f->blocks[f->nblocks];
        memset(b, 0, sizeof(*b));
        b->id = f->nblocks;
        b->first = -1;
        b->last = -1;
        b->safepoint_id = -1;
        return f->nblocks++;
    }
}

uint32_t gt_inst_new(GtFunc *f, uint32_t block, GtOp op, const GtOperand *ops, uint32_t nops) {
    uint32_t idx;
    GtInst *ins;
    if (nops > 8) nops = 8;
    if (f->ninsts == f->insts_cap) {
        f->insts_cap = f->insts_cap ? f->insts_cap * 2 : 32;
        f->insts = (GtInst *)gt_xrealloc(f->insts, f->insts_cap * sizeof(GtInst));
    }
    idx = f->ninsts++;
    ins = &f->insts[idx];
    memset(ins, 0, sizeof(*ins));
    ins->op = (uint8_t)op;
    ins->nops = (uint8_t)nops;
    ins->next = -1;
    if (nops && ops) memcpy(ins->ops, ops, nops * sizeof(GtOperand));

    if (block < f->nblocks) {
        GtBlock *b = &f->blocks[block];
        if (b->last < 0) {
            b->first = (int32_t)idx;
        } else {
            f->insts[b->last].next = (int32_t)idx;
        }
        b->last = (int32_t)idx;
    }
    return idx;
}

#include "gt_ir.h"

/* LIR 层小优化：
 * 1) 块内常量折叠（MOV imm / 常量二元运算 / 常量移位）
 * 2) 死指令删除（结果从未被使用的纯指令）
 * 保守策略：块的入口状态一律视为未知（不跨块传播），DIV/MOD/LOAD/CALL 不参与折叠或删除。 */

typedef struct Cv {
    uint8_t known;
    int64_t v;
} Cv;

static bool pure_op(GtOp op) {
    switch (op) {
    case GT_OP_MOV:
    case GT_OP_ADD:
    case GT_OP_SUB:
    case GT_OP_MUL:
    case GT_OP_AND:
    case GT_OP_OR:
    case GT_OP_XOR:
    case GT_OP_NOT:
    case GT_OP_NEG:
    case GT_OP_SHL:
    case GT_OP_SHR:
    case GT_OP_SAR:
    case GT_OP_LEA:
        return true;
    default:
        return false;
    }
}

static bool const_of(const Cv *cv, uint32_t ncv, const GtOperand *o, int64_t *out) {
    if (o->kind == GT_OK_IMM) {
        *out = o->imm;
        return true;
    }
    if (o->kind == GT_OK_VREG && o->id >= 0 && (uint32_t)o->id < ncv && cv[o->id].known) {
        *out = cv[o->id].v;
        return true;
    }
    return false;
}

static void note_use(const GtOperand *o, uint32_t *uses, uint32_t nuses) {
    if (o->kind == GT_OK_VREG && o->id >= 0 && (uint32_t)o->id < nuses) uses[o->id]++;
    if (o->kind == GT_OK_MEM) {
        if (o->id >= 0 && (uint32_t)o->id < nuses) uses[o->id]++;
        if (o->index >= 0 && (uint32_t)o->index < nuses) uses[o->index]++;
    }
}

static uint32_t count_uses(const GtFunc *f, uint32_t *uses, uint32_t nuses) {
    uint32_t i, j, total = 0;
    for (i = 0; i < f->ninsts; i++) {
        const GtInst *ins = &f->insts[i];
        GtOp op = (GtOp)ins->op;
        bool defs = gt_op_defines_first(op);
        for (j = 0; j < ins->nops; j++) {
            if (j == 0 && defs) continue;
            note_use(&ins->ops[j], uses, nuses);
            total++;
        }
    }
    return total;
}

static bool fold_value(GtOp op, int64_t a, int64_t b, int bits, int64_t *out) {
    uint64_t r = 0;
    switch (op) {
    case GT_OP_ADD: r = (uint64_t)a + (uint64_t)b; break;
    case GT_OP_SUB: r = (uint64_t)a - (uint64_t)b; break;
    case GT_OP_MUL: r = (uint64_t)a * (uint64_t)b; break;
    case GT_OP_AND: r = (uint64_t)a & (uint64_t)b; break;
    case GT_OP_OR: r = (uint64_t)a | (uint64_t)b; break;
    case GT_OP_XOR: r = (uint64_t)a ^ (uint64_t)b; break;
    case GT_OP_SHL: r = (uint64_t)a << ((uint64_t)b & 63u); break;
    case GT_OP_SHR: r = (uint64_t)a >> ((uint64_t)b & 63u); break;
    case GT_OP_SAR: r = (uint64_t)(a >> ((uint64_t)b & 63u)); break;
    default: return false;
    }
    if (bits == 32) r = (uint64_t)(int64_t)(int32_t)(uint32_t)r;
    *out = (int64_t)r;
    return true;
}

static bool fold_inst(GtInst *ins, Cv *cv, uint32_t ncv, int bits) {
    GtOp op = (GtOp)ins->op;
    int64_t a, b, r;
    uint32_t d;

    if (!gt_op_defines_first(op) || ins->nops < 2 || ins->ops[0].kind != GT_OK_VREG) return false;
    d = (uint32_t)ins->ops[0].id;
    if (d >= ncv) return false;

    if (op == GT_OP_MOV) {
        if (ins->ops[1].kind == GT_OK_IMM) {
            cv[d].known = 1;
            cv[d].v = ins->ops[1].imm;
        } else if (ins->ops[1].kind == GT_OK_VREG && ins->ops[1].id >= 0 &&
                   (uint32_t)ins->ops[1].id < ncv) {
            cv[d] = cv[ins->ops[1].id];
        } else {
            cv[d].known = 0;
        }
        return false;
    }

    /* 常量二元运算 / 移位 */
    if (!pure_op(op) || ins->nops < 3) {
        cv[d].known = 0;
        return false;
    }
    if (!const_of(cv, ncv, &ins->ops[1], &a) || !const_of(cv, ncv, &ins->ops[2], &b)) {
        cv[d].known = 0;
        return false;
    }
    if (!fold_value(op, a, b, bits, &r)) {
        cv[d].known = 0;
        return false;
    }
    ins->op = GT_OP_MOV;
    ins->nops = 2;
    ins->ops[1] = gt_op_imm(r, ins->ops[0].size ? ins->ops[0].size : 8);
    cv[d].known = 1;
    cv[d].v = r;
    return true;
}

static void dec_uses(const GtInst *ins, uint32_t *uses, uint32_t nuses) {
    uint32_t j;
    bool defs = gt_op_defines_first((GtOp)ins->op);
    for (j = 0; j < ins->nops; j++) {
        if (j == 0 && defs) continue;
        if (ins->ops[j].kind == GT_OK_VREG && ins->ops[j].id >= 0 && (uint32_t)ins->ops[j].id < nuses)
            uses[ins->ops[j].id]--;
        if (ins->ops[j].kind == GT_OK_MEM) {
            if (ins->ops[j].id >= 0 && (uint32_t)ins->ops[j].id < nuses) uses[ins->ops[j].id]--;
            if (ins->ops[j].index >= 0 && (uint32_t)ins->ops[j].index < nuses) uses[ins->ops[j].index]--;
        }
    }
}

static uint32_t dce_block(GtFunc *f, GtBlock *b, uint32_t *uses, uint32_t nuses) {
    int32_t cur = b->first, prev = -1;
    uint32_t removed = 0;
    while (cur >= 0) {
        GtInst *ins = &f->insts[cur];
        int32_t next = ins->next;
        bool dead = pure_op((GtOp)ins->op) && gt_op_defines_first((GtOp)ins->op) && ins->nops >= 1 &&
                    ins->ops[0].kind == GT_OK_VREG && ins->ops[0].id >= 0 &&
                    (uint32_t)ins->ops[0].id < nuses && uses[ins->ops[0].id] == 0;
        if (dead) {
            dec_uses(ins, uses, nuses);
            if (prev >= 0) f->insts[prev].next = next;
            else b->first = next;
            if (b->last == cur) b->last = prev;
            removed++;
        } else {
            prev = cur;
        }
        cur = next;
    }
    return removed;
}

uint32_t gt_lir_opt(GtFunc *f) {
    uint32_t i, ncv = f->vreg_count + 64u;
    uint32_t *uses;
    Cv *cv;
    uint32_t changed = 0;

    if (!f) return 0;
    uses = (uint32_t *)gt_xcalloc(ncv, sizeof(uint32_t));
    cv = (Cv *)gt_xcalloc(ncv, sizeof(Cv));

    for (;;) {
        uint32_t removed = 0;
        count_uses(f, uses, ncv);
        for (i = 0; i < f->nblocks; i++) {
            int32_t cur = f->blocks[i].first;
            /* 块内常量状态：块入口一律未知 */
            memset(cv, 0, ncv * sizeof(Cv));
            while (cur >= 0) {
                GtInst *ins = &f->insts[cur];
                if (fold_inst(ins, cv, ncv, f->bits)) changed++;
                cur = ins->next;
            }
            removed += dce_block(f, &f->blocks[i], uses, ncv);
        }
        changed += removed;
        if (removed == 0) break;
    }

    free(cv);
    free(uses);
    return changed;
}

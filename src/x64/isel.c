#include "gt_codegen.h"

#include "gt_x64.h"

typedef struct CgFix {
    uint32_t disp_off;
    uint32_t label;
} CgFix;

typedef struct CgReloc {
    uint32_t off;
    char sym[128];
} CgReloc;

typedef struct Cg {
    const GtFunc *f;
    GtRegPlan plan;
    GtBuf *code;
    CgFix *fix;
    uint32_t nfix;
    uint32_t fix_cap;
    CgReloc *rel;
    uint32_t nrel;
    uint32_t rel_cap;
    int32_t *block_off;
    GtObject *obj;
    uint32_t text_sec;
    uint32_t text_base;
    char emsg[192];
    bool failed;
} Cg;

static const GtX64Mode M = GT_X64_MODE_64;

static void cg_error(Cg *cg, const char *fmt, const char *what) {
    if (cg->failed) return;
    snprintf(cg->emsg, sizeof(cg->emsg), fmt, what ? what : "");
    cg->failed = true;
}

static GtMem vmem(Cg *cg, int32_t vreg) {
    GtMem m;
    m.base = GT_RBP;
    m.index = -1;
    m.scale = 1;
    m.disp = gt_regalloc_slot_off(&cg->plan, vreg);
    m.rip = false;
    return m;
}

static void load_vreg(Cg *cg, int32_t vreg, int reg) {
    GtMem m = vmem(cg, vreg);
    gt_x64_mov_r_m(cg->code, M, reg, &m, 8);
}

static void store_vreg(Cg *cg, int32_t vreg, int reg) {
    GtMem m = vmem(cg, vreg);
    gt_x64_mov_m_r(cg->code, M, &m, reg, 8);
}

static void store_imm(Cg *cg, int32_t vreg, int64_t imm) {
    GtMem m = vmem(cg, vreg);
    if (imm >= INT32_MIN && imm <= INT32_MAX) {
        gt_x64_mov_m_imm32(cg->code, M, &m, (int32_t)imm, 8);
    } else {
        gt_x64_mov_ri(cg->code, M, GT_R10, (uint64_t)imm);
        gt_x64_mov_m_r(cg->code, M, &m, GT_R10, 8);
    }
}

static void add_reloc(Cg *cg, uint32_t off, const char *sym) {
    if (cg->nrel == cg->rel_cap) {
        cg->rel_cap = cg->rel_cap ? cg->rel_cap * 2 : 8;
        cg->rel = (CgReloc *)gt_xrealloc(cg->rel, cg->rel_cap * sizeof(CgReloc));
    }
    cg->rel[cg->nrel].off = off;
    snprintf(cg->rel[cg->nrel].sym, sizeof(cg->rel[cg->nrel].sym), "%s", sym);
    cg->nrel++;
}

static void add_fix(Cg *cg, uint32_t disp_off, uint32_t label) {
    if (cg->nfix == cg->fix_cap) {
        cg->fix_cap = cg->fix_cap ? cg->fix_cap * 2 : 8;
        cg->fix = (CgFix *)gt_xrealloc(cg->fix, cg->fix_cap * sizeof(CgFix));
    }
    cg->fix[cg->nfix].disp_off = disp_off;
    cg->fix[cg->nfix].label = label;
    cg->nfix++;
}

static void emit_prologue(Cg *cg) {
    gt_x64_push(cg->code, M, GT_RBP);
    gt_x64_mov_rr(cg->code, M, GT_RBP, GT_RSP);
    if (cg->plan.frame_size) gt_x64_alu_ri(cg->code, M, GT_ALU_SUB, GT_RSP, (int32_t)cg->plan.frame_size);
}

static void emit_epilogue(Cg *cg) {
    gt_x64_mov_rr(cg->code, M, GT_RSP, GT_RBP);
    gt_x64_pop(cg->code, M, GT_RBP);
    gt_x64_ret(cg->code);
}

static void emit_binary(Cg *cg, const GtInst *ins) {
    GtX64Mode m = M;
    load_vreg(cg, ins->ops[1].id, GT_R10);
    load_vreg(cg, ins->ops[2].id, GT_R11);
    switch ((GtOp)ins->op) {
    case GT_OP_ADD: gt_x64_alu_rr(cg->code, m, GT_ALU_ADD, GT_R10, GT_R11); break;
    case GT_OP_SUB: gt_x64_alu_rr(cg->code, m, GT_ALU_SUB, GT_R10, GT_R11); break;
    case GT_OP_AND: gt_x64_alu_rr(cg->code, m, GT_ALU_AND, GT_R10, GT_R11); break;
    case GT_OP_OR: gt_x64_alu_rr(cg->code, m, GT_ALU_OR, GT_R10, GT_R11); break;
    case GT_OP_XOR: gt_x64_alu_rr(cg->code, m, GT_ALU_XOR, GT_R10, GT_R11); break;
    case GT_OP_MUL: gt_x64_imul_rr(cg->code, m, GT_R10, GT_R11); break;
    default: cg_error(cg, "不支持的二元运算 %s", gt_op_name((GtOp)ins->op)); return;
    }
    store_vreg(cg, ins->ops[0].id, GT_R10);
}

static void emit_divmod(Cg *cg, const GtInst *ins) {
    bool want_mod = ((GtOp)ins->op == GT_OP_MOD);
    load_vreg(cg, ins->ops[1].id, GT_RAX);
    gt_x64_cqo(cg->code, M);
    load_vreg(cg, ins->ops[2].id, GT_R10);
    gt_x64_idiv(cg->code, M, GT_R10);
    store_vreg(cg, ins->ops[0].id, want_mod ? GT_RDX : GT_RAX);
}

static void emit_shift(Cg *cg, const GtInst *ins) {
    GtShiftOp sop;
    switch ((GtOp)ins->op) {
    case GT_OP_SHL: sop = GT_SHIFT_SHL; break;
    case GT_OP_SHR: sop = GT_SHIFT_SHR; break;
    case GT_OP_SAR: sop = GT_SHIFT_SAR; break;
    default: cg_error(cg, "不支持的移位 %s", gt_op_name((GtOp)ins->op)); return;
    }
    load_vreg(cg, ins->ops[1].id, GT_R10);
    if (ins->ops[2].kind == GT_OK_IMM) {
        gt_x64_shift_imm(cg->code, M, sop, GT_R10, (uint8_t)ins->ops[2].imm);
    } else if (ins->ops[2].kind == GT_OK_VREG) {
        load_vreg(cg, ins->ops[2].id, GT_RCX);
        gt_x64_shift_cl(cg->code, M, sop, GT_R10);
    } else {
        cg_error(cg, "移位量不支持 %s", gt_op_name((GtOp)ins->op));
        return;
    }
    store_vreg(cg, ins->ops[0].id, GT_R10);
}

static void emit_load_store(Cg *cg, const GtInst *ins) {
    const GtOperand *memop;
    int32_t base_vreg;
    int32_t disp;
    GtMem m;

    if ((GtOp)ins->op == GT_OP_LOAD) {
        memop = &ins->ops[1];
    } else {
        memop = &ins->ops[0];
    }
    if (memop->kind != GT_OK_MEM || memop->index >= 0) {
        cg_error(cg, "仅支持 [base+disp] 形式（%s）", gt_op_name((GtOp)ins->op));
        return;
    }
    base_vreg = memop->id;
    disp = memop->disp;
    if (base_vreg < 0) {
        m.base = -1;
        m.index = -1;
        m.scale = 1;
        m.disp = disp;
        m.rip = false;
    } else {
        load_vreg(cg, base_vreg, GT_R11);
        m.base = GT_R11;
        m.index = -1;
        m.scale = 1;
        m.disp = disp;
        m.rip = false;
    }

    if ((GtOp)ins->op == GT_OP_LOAD) {
        gt_x64_mov_r_m(cg->code, M, GT_R10, &m, 8);
        store_vreg(cg, ins->ops[0].id, GT_R10);
    } else {
        load_vreg(cg, ins->ops[1].id, GT_R10);
        gt_x64_mov_m_r(cg->code, M, &m, GT_R10, 8);
    }
}

static void emit_lea(Cg *cg, const GtInst *ins) {
    const GtOperand *memop = &ins->ops[1];
    GtMem m;
    if (memop->kind != GT_OK_MEM || memop->index >= 0) {
        cg_error(cg, "lea 仅支持 [base+disp]（%s）", gt_op_name((GtOp)ins->op));
        return;
    }
    if (memop->id >= 0) {
        load_vreg(cg, memop->id, GT_R10);
        m.base = GT_R10;
    } else {
        m.base = -1;
    }
    m.index = -1;
    m.scale = 1;
    m.disp = memop->disp;
    m.rip = false;
    gt_x64_lea(cg->code, M, GT_R10, &m);
    store_vreg(cg, ins->ops[0].id, GT_R10);
}

static void emit_call(Cg *cg, const GtInst *ins) {
    static const int arg_regs[4] = {GT_RCX, GT_RDX, GT_R8, GT_R9};
    uint32_t nargs, i;
    const char *target = NULL;

    if (ins->nops < 2) {
        cg_error(cg, "call 缺少目标 %s", "");
        return;
    }
    if (ins->ops[1].kind == GT_OK_SYM) {
        target = ins->ops[1].sym;
    } else {
        cg_error(cg, "call 目标暂只支持符号 %s", "");
        return;
    }
    nargs = ins->nops > 2 ? ins->nops - 2 : 0;
    if (nargs > 4) {
        cg_error(cg, "call 参数超过 4 个（%s）", target);
        return;
    }
    for (i = 0; i < nargs; i++) {
        if (ins->ops[2 + i].kind != GT_OK_VREG && ins->ops[2 + i].kind != GT_OK_IMM) {
            cg_error(cg, "call 参数类型不支持 %s", target);
            return;
        }
        if (ins->ops[2 + i].kind == GT_OK_IMM) {
            gt_x64_mov_ri(cg->code, M, arg_regs[i], (uint64_t)ins->ops[2 + i].imm);
        } else {
            load_vreg(cg, ins->ops[2 + i].id, arg_regs[i]);
        }
    }
    if (strncmp(target, "__imp_", 6) == 0) {
        GtMem rip;
        rip.base = -1;
        rip.index = -1;
        rip.scale = 1;
        rip.disp = 0;
        rip.rip = true;
        gt_x64_call_mem(cg->code, M, &rip);
    } else {
        gt_x64_call_rel32(cg->code, 0);
    }
    add_reloc(cg, (uint32_t)cg->code->len - 4, target);
    if (ins->ops[0].kind == GT_OK_VREG) store_vreg(cg, ins->ops[0].id, GT_RAX);
}

static void emit_unary(Cg *cg, const GtInst *ins) {
    load_vreg(cg, ins->ops[1].id, GT_R10);
    if ((GtOp)ins->op == GT_OP_NEG) {
        gt_x64_neg(cg->code, M, GT_R10);
    } else {
        gt_x64_not(cg->code, M, GT_R10);
    }
    store_vreg(cg, ins->ops[0].id, GT_R10);
}

static void emit_inst(Cg *cg, const GtInst *ins) {
    switch ((GtOp)ins->op) {
    case GT_OP_NOP:
    case GT_OP_SAFEPOINT:
        break;
    case GT_OP_MOV:
        if (ins->nops < 2) {
            cg_error(cg, "mov 操作数不足 %s", "");
            return;
        }
        if (ins->ops[1].kind == GT_OK_IMM) {
            store_imm(cg, ins->ops[0].id, ins->ops[1].imm);
        } else if (ins->ops[1].kind == GT_OK_VREG) {
            load_vreg(cg, ins->ops[1].id, GT_R10);
            store_vreg(cg, ins->ops[0].id, GT_R10);
        } else {
            cg_error(cg, "mov 源操作数不支持 %s", "");
        }
        break;
    case GT_OP_ADD:
    case GT_OP_SUB:
    case GT_OP_MUL:
    case GT_OP_AND:
    case GT_OP_OR:
    case GT_OP_XOR:
        emit_binary(cg, ins);
        break;
    case GT_OP_DIV:
    case GT_OP_MOD:
        emit_divmod(cg, ins);
        break;
    case GT_OP_SHL:
    case GT_OP_SHR:
    case GT_OP_SAR:
        emit_shift(cg, ins);
        break;
    case GT_OP_NEG:
    case GT_OP_NOT:
        emit_unary(cg, ins);
        break;
    case GT_OP_CMP:
    case GT_OP_TEST:
        load_vreg(cg, ins->ops[0].id, GT_R10);
        load_vreg(cg, ins->ops[1].id, GT_R11);
        if ((GtOp)ins->op == GT_OP_CMP) {
            gt_x64_alu_rr(cg->code, M, GT_ALU_CMP, GT_R10, GT_R11);
        } else {
            gt_x64_test_rr(cg->code, M, GT_R10, GT_R11);
        }
        break;
    case GT_OP_JMP: {
        gt_x64_jmp_rel32(cg->code, 0);
        add_fix(cg, (uint32_t)cg->code->len - 4, (uint32_t)ins->ops[0].id);
        break;
    }
    case GT_OP_JCC: {
        GtCond cond = (GtCond)(int)ins->ops[0].imm;
        gt_x64_jcc_rel32(cg->code, cond, 0);
        add_fix(cg, (uint32_t)cg->code->len - 4, (uint32_t)ins->ops[1].id);
        break;
    }
    case GT_OP_CALL:
        emit_call(cg, ins);
        break;
    case GT_OP_RET:
        emit_epilogue(cg);
        break;
    case GT_OP_LOAD:
    case GT_OP_STORE:
        emit_load_store(cg, ins);
        break;
    case GT_OP_LEA:
        emit_lea(cg, ins);
        break;
    case GT_OP_TRAP:
        gt_buf_u8(cg->code, 0x0F);
        gt_buf_u8(cg->code, 0x0B); /* ud2 */
        break;
    default:
        cg_error(cg, "isel: 未实现的操作 %s", gt_op_name((GtOp)ins->op));
        break;
    }
}

static bool emit_function(Cg *cg) {
    uint32_t bi;

    emit_prologue(cg);
    for (bi = 0; bi < cg->f->nblocks; bi++) {
        const GtBlock *b = &cg->f->blocks[bi];
        int32_t cur = b->first;
        cg->block_off[bi] = (int32_t)cg->code->len;
        while (cur >= 0) {
            emit_inst(cg, &cg->f->insts[cur]);
            if (cg->failed) return false;
            cur = cg->f->insts[cur].next;
        }
    }
    /* 回填块内跳转 */
    {
        uint32_t k;
        for (k = 0; k < cg->nfix; k++) {
            uint32_t label = cg->fix[k].label;
            int32_t target;
            int32_t disp;
            if (label >= cg->f->nblocks || cg->block_off[label] < 0) {
                cg_error(cg, "isel: 跳转目标 bb%d 未定义", "");
                return false;
            }
            target = cg->block_off[label];
            disp = target - (int32_t)(cg->fix[k].disp_off + 4);
            memcpy(cg->code->data + cg->fix[k].disp_off, &disp, 4);
        }
    }
    return true;
}

GtObject *gt_codegen_build(const GtFunc *const *funcs, uint32_t nfuncs, char *err, size_t errcap) {
    GtObject *obj = gt_obj_new();
    uint32_t text_sec = gt_obj_add_section(obj, ".text", GT_SEC_TEXT, 16);
    uint32_t fi;

    if (!funcs || nfuncs == 0) {
        if (err && errcap) snprintf(err, errcap, "codegen: 没有函数\n");
        gt_obj_free(obj);
        return NULL;
    }
    for (fi = 0; fi < nfuncs; fi++) {
        Cg cg;
        uint32_t off;
        uint32_t k;
        memset(&cg, 0, sizeof(cg));
        cg.f = funcs[fi];
        cg.obj = obj;
        cg.text_sec = text_sec;
        cg.code = gt_buf_new();
        gt_regalloc_plan(cg.f, &cg.plan);
        cg.block_off = (int32_t *)gt_xmalloc(sizeof(int32_t) * (cg.f->nblocks ? cg.f->nblocks : 1));
        for (k = 0; k < cg.f->nblocks; k++) cg.block_off[k] = -1;

        if (!emit_function(&cg)) {
            if (err && errcap) snprintf(err, errcap, "codegen(%s): %s\n", cg.f->name, cg.emsg);
            free(cg.fix);
            free(cg.rel);
            free(cg.block_off);
            gt_buf_free(cg.code);
            gt_obj_free(obj);
            return NULL;
        }
        off = gt_obj_reserve(obj, text_sec, (uint32_t)cg.code->len);
        gt_obj_write_bytes(obj, text_sec, off, cg.code->data, (uint32_t)cg.code->len);
        gt_obj_add_symbol(obj, cg.f->name, GT_SYM_GLOBAL, text_sec, off, NULL);
        for (k = 0; k < cg.nrel; k++) {
            gt_obj_add_reloc(obj, text_sec, off + cg.rel[k].off, GT_RELOC_REL32, cg.rel[k].sym, 0);
        }
        free(cg.fix);
        free(cg.rel);
        free(cg.block_off);
        gt_buf_free(cg.code);
    }
    return obj;
}

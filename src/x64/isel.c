#include "gt_codegen.h"

#include "gt_x64.h"

typedef struct CgFix {
    uint32_t disp_off;
    uint32_t label;
} CgFix;

typedef struct CgReloc {
    uint32_t off;
    char sym[128];
    GtRelocKind kind;
} CgReloc;

typedef struct Cg {
    const GtFunc *f;
    const GtAbi *abi;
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
    GtX64Mode mode;
    int s0; /* 暂存寄存器 0 */
    int s1; /* 暂存寄存器 1（不能与 s0 / div 的 EAX:EDX 冲突） */
    char emsg[192];
    bool failed;
} Cg;

static void cg_error(Cg *cg, const char *fmt, const char *what) {
    if (cg->failed) return;
    snprintf(cg->emsg, sizeof(cg->emsg), fmt, what ? what : "");
    cg->failed = true;
}

static GtMem off_mem(int32_t off) {
    GtMem m;
    m.base = GT_RBP;
    m.index = -1;
    m.scale = 1;
    m.disp = off;
    m.rip = false;
    return m;
}

static GtMem abs_mem(void) {
    GtMem m;
    m.base = -1;
    m.index = -1;
    m.scale = 1;
    m.disp = 0;
    m.rip = false;
    return m;
}

static int32_t vreg_reg(Cg *cg, int32_t vreg) {
    if (vreg < 0 || (uint32_t)vreg >= cg->plan.nvregs) return -1;
    return cg->plan.vreg_reg[vreg];
}

/* 把虚拟寄存器读入 scratch 寄存器 */
static void read_vreg(Cg *cg, int32_t vreg, int scratch) {
    int32_t reg = vreg_reg(cg, vreg);
    if (reg >= 0) {
        if (reg != scratch) gt_x64_mov_rr(cg->code, cg->mode, scratch, reg);
    } else {
        GtMem m = off_mem(gt_regalloc_vreg_off(&cg->plan, vreg));
        gt_x64_mov_r_m(cg->code, cg->mode, scratch, &m, 8);
    }
}

/* 把 scratch 寄存器写回虚拟寄存器 */
static void write_vreg(Cg *cg, int32_t vreg, int scratch) {
    int32_t reg = vreg_reg(cg, vreg);
    if (reg >= 0) {
        if (reg != scratch) gt_x64_mov_rr(cg->code, cg->mode, reg, scratch);
    } else {
        GtMem m = off_mem(gt_regalloc_vreg_off(&cg->plan, vreg));
        gt_x64_mov_m_r(cg->code, cg->mode, &m, scratch, 8);
    }
}

static void write_imm(Cg *cg, int32_t vreg, int64_t imm) {
    int32_t reg = vreg_reg(cg, vreg);
    if (imm >= INT32_MIN && imm <= INT32_MAX) {
        if (reg >= 0) {
            gt_x64_mov_ri(cg->code, cg->mode, reg, (uint64_t)imm);
        } else {
            GtMem m = off_mem(gt_regalloc_vreg_off(&cg->plan, vreg));
            gt_x64_mov_m_imm32(cg->code, cg->mode, &m, (int32_t)imm, 8);
        }
    } else {
        gt_x64_mov_ri(cg->code, cg->mode, cg->s0, (uint64_t)imm);
        write_vreg(cg, vreg, cg->s0);
    }
}

static void add_reloc(Cg *cg, uint32_t off, const char *sym, GtRelocKind kind) {
    if (cg->nrel == cg->rel_cap) {
        cg->rel_cap = cg->rel_cap ? cg->rel_cap * 2 : 8;
        cg->rel = (CgReloc *)gt_xrealloc(cg->rel, cg->rel_cap * sizeof(CgReloc));
    }
    cg->rel[cg->nrel].off = off;
    cg->rel[cg->nrel].kind = kind;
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
    uint32_t i;
    gt_x64_push(cg->code, cg->mode, GT_RBP);
    gt_x64_mov_rr(cg->code, cg->mode, GT_RBP, GT_RSP);
    if (cg->plan.frame_size) gt_x64_alu_ri(cg->code, cg->mode, GT_ALU_SUB, GT_RSP, (int32_t)cg->plan.frame_size);
    for (i = 0; i < cg->plan.nsaves; i++) {
        GtMem m = off_mem(cg->plan.save_off[i]);
        gt_x64_mov_m_r(cg->code, cg->mode, &m, cg->plan.save_reg[i], 8);
    }
}

static void emit_epilogue(Cg *cg) {
    uint32_t i = cg->plan.nsaves;
    while (i > 0) {
        GtMem m;
        i--;
        m = off_mem(cg->plan.save_off[i]);
        gt_x64_mov_r_m(cg->code, cg->mode, cg->plan.save_reg[i], &m, 8);
    }
    gt_x64_mov_rr(cg->code, cg->mode, GT_RSP, GT_RBP);
    gt_x64_pop(cg->code, cg->mode, GT_RBP);
    gt_x64_ret(cg->code);
}

static GtAluOp alu_of(GtOp op) {
    switch (op) {
    case GT_OP_ADD: return GT_ALU_ADD;
    case GT_OP_SUB: return GT_ALU_SUB;
    case GT_OP_AND: return GT_ALU_AND;
    case GT_OP_OR: return GT_ALU_OR;
    case GT_OP_XOR: return GT_ALU_XOR;
    default: return GT_ALU_ADD;
    }
}

/* 二元运算：支持寄存器/立即数第二操作数，并在 dst==src 时直接就地运算 */
static void emit_binary(Cg *cg, const GtInst *ins) {
    GtOp op = (GtOp)ins->op;
    int32_t d = ins->ops[0].id;
    int32_t dreg = vreg_reg(cg, d);
    bool inplace = (ins->ops[1].kind == GT_OK_VREG && ins->ops[1].id == d && dreg >= 0);
    int acc;

    if (inplace) {
        acc = dreg;
    } else if (ins->ops[1].kind == GT_OK_IMM) {
        gt_x64_mov_ri(cg->code, cg->mode, cg->s0, (uint64_t)ins->ops[1].imm);
        acc = cg->s0;
    } else {
        read_vreg(cg, ins->ops[1].id, cg->s0);
        acc = cg->s0;
    }

    if (ins->ops[2].kind == GT_OK_IMM) {
        int64_t iv = ins->ops[2].imm;
        if (op == GT_OP_MUL) {
            if (iv >= INT32_MIN && iv <= INT32_MAX) {
                gt_x64_imul_ri(cg->code, cg->mode, acc, acc, (int32_t)iv);
            } else {
                gt_x64_mov_ri(cg->code, cg->mode, cg->s1, (uint64_t)iv);
                gt_x64_imul_rr(cg->code, cg->mode, acc, cg->s1);
            }
        } else if (iv >= INT32_MIN && iv <= INT32_MAX) {
            gt_x64_alu_ri(cg->code, cg->mode, alu_of(op), acc, (int32_t)iv);
        } else {
            gt_x64_mov_ri(cg->code, cg->mode, cg->s1, (uint64_t)iv);
            gt_x64_alu_rr(cg->code, cg->mode, alu_of(op), acc, cg->s1);
        }
    } else {
        read_vreg(cg, ins->ops[2].id, cg->s1);
        if (op == GT_OP_MUL) gt_x64_imul_rr(cg->code, cg->mode, acc, cg->s1);
        else gt_x64_alu_rr(cg->code, cg->mode, alu_of(op), acc, cg->s1);
    }
    if (!inplace) write_vreg(cg, d, acc);
}

static void emit_divmod(Cg *cg, const GtInst *ins) {
    bool want_mod = ((GtOp)ins->op == GT_OP_MOD);
    read_vreg(cg, ins->ops[1].id, GT_RAX);
    gt_x64_cqo(cg->code, cg->mode);
    read_vreg(cg, ins->ops[2].id, cg->s1);
    gt_x64_idiv(cg->code, cg->mode, cg->s1);
    write_vreg(cg, ins->ops[0].id, want_mod ? GT_RDX : GT_RAX);
}

static void emit_shift(Cg *cg, const GtInst *ins) {
    GtShiftOp sop;
    switch ((GtOp)ins->op) {
    case GT_OP_SHL: sop = GT_SHIFT_SHL; break;
    case GT_OP_SHR: sop = GT_SHIFT_SHR; break;
    case GT_OP_SAR: sop = GT_SHIFT_SAR; break;
    default: cg_error(cg, "不支持的移位 %s", gt_op_name((GtOp)ins->op)); return;
    }
    read_vreg(cg, ins->ops[1].id, cg->s0);
    if (ins->ops[2].kind == GT_OK_IMM) {
        gt_x64_shift_imm(cg->code, cg->mode, sop, cg->s0, (uint8_t)ins->ops[2].imm);
    } else if (ins->ops[2].kind == GT_OK_VREG) {
        read_vreg(cg, ins->ops[2].id, GT_RCX);
        gt_x64_shift_cl(cg->code, cg->mode, sop, cg->s0);
    } else {
        cg_error(cg, "移位量不支持 %s", gt_op_name((GtOp)ins->op));
        return;
    }
    write_vreg(cg, ins->ops[0].id, cg->s0);
}

static void emit_load_store(Cg *cg, const GtInst *ins) {
    const GtOperand *memop = ((GtOp)ins->op == GT_OP_LOAD) ? &ins->ops[1] : &ins->ops[0];
    GtMem m;
    if (memop->kind != GT_OK_MEM || memop->index >= 0) {
        cg_error(cg, "仅支持 [base+disp] 形式（%s）", gt_op_name((GtOp)ins->op));
        return;
    }
    if (memop->id >= 0) {
        read_vreg(cg, memop->id, cg->s1);
        m.base = cg->s1;
    } else {
        m.base = -1;
    }
    m.index = -1;
    m.scale = 1;
    m.disp = memop->disp;
    m.rip = false;

    if ((GtOp)ins->op == GT_OP_LOAD) {
        gt_x64_mov_r_m(cg->code, cg->mode, cg->s0, &m, 8);
        write_vreg(cg, ins->ops[0].id, cg->s0);
    } else {
        read_vreg(cg, ins->ops[1].id, cg->s0);
        gt_x64_mov_m_r(cg->code, cg->mode, &m, cg->s0, 8);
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
        read_vreg(cg, memop->id, cg->s0);
        m.base = cg->s0;
    } else {
        m.base = -1;
    }
    m.index = -1;
    m.scale = 1;
    m.disp = memop->disp;
    m.rip = false;
    gt_x64_lea(cg->code, cg->mode, cg->s0, &m);
    write_vreg(cg, ins->ops[0].id, cg->s0);
}

static void emit_call(Cg *cg, const GtInst *ins) {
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
    if (!cg->abi->stack_args) {
        if (nargs > (uint32_t)cg->abi->n_arg_regs) {
            cg_error(cg, "call 参数超过寄存器传参上限（%s）", target);
            return;
        }
        for (i = 0; i < nargs; i++) {
            const GtOperand *a = &ins->ops[2 + i];
            int reg = cg->abi->arg_regs[i];
            if (a->kind == GT_OK_IMM) {
                gt_x64_mov_ri(cg->code, cg->mode, reg, (uint64_t)a->imm);
            } else if (a->kind == GT_OK_VREG) {
                read_vreg(cg, a->id, reg);
            } else {
                cg_error(cg, "call 参数类型不支持 %s", target);
                return;
            }
        }
    } else {
        /* cdecl：从右到左压栈 */
        for (i = nargs; i > 0; i--) {
            const GtOperand *a = &ins->ops[1 + i];
            if (a->kind == GT_OK_IMM) {
                gt_x64_push_imm(cg->code, (int32_t)a->imm);
            } else if (a->kind == GT_OK_VREG) {
                read_vreg(cg, a->id, cg->s0);
                gt_x64_push(cg->code, cg->mode, cg->s0);
            } else {
                cg_error(cg, "call 参数类型不支持 %s", target);
                return;
            }
        }
    }

    if (strncmp(target, "__imp_", 6) == 0) {
        if (cg->mode == GT_X64_MODE_64) {
            GtMem rip = abs_mem();
            rip.rip = true;
            gt_x64_call_mem(cg->code, cg->mode, &rip);
            add_reloc(cg, (uint32_t)cg->code->len - 4, target, GT_RELOC_REL32);
        } else {
            GtMem abs = abs_mem();
            gt_x64_call_mem(cg->code, cg->mode, &abs);
            add_reloc(cg, (uint32_t)cg->code->len - 4, target, GT_RELOC_ABS32);
        }
    } else {
        gt_x64_call_rel32(cg->code, 0);
        add_reloc(cg, (uint32_t)cg->code->len - 4, target, GT_RELOC_REL32);
    }
    if (cg->abi->stack_args && nargs) {
        gt_x64_alu_ri(cg->code, cg->mode, GT_ALU_ADD, GT_RSP, (int32_t)(nargs * 4));
    }
    if (ins->ops[0].kind == GT_OK_VREG) write_vreg(cg, ins->ops[0].id, GT_RAX);
}

static void emit_unary(Cg *cg, const GtInst *ins) {
    read_vreg(cg, ins->ops[1].id, cg->s0);
    if ((GtOp)ins->op == GT_OP_NEG) {
        gt_x64_neg(cg->code, cg->mode, cg->s0);
    } else {
        gt_x64_not(cg->code, cg->mode, cg->s0);
    }
    write_vreg(cg, ins->ops[0].id, cg->s0);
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
            write_imm(cg, ins->ops[0].id, ins->ops[1].imm);
        } else if (ins->ops[1].kind == GT_OK_VREG) {
            if (ins->ops[1].id == ins->ops[0].id) break; /* 自赋值：消除 */
            read_vreg(cg, ins->ops[1].id, cg->s0);
            write_vreg(cg, ins->ops[0].id, cg->s0);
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
        read_vreg(cg, ins->ops[0].id, cg->s0);
        if (ins->ops[1].kind == GT_OK_IMM) {
            gt_x64_alu_ri(cg->code, cg->mode, (GtOp)ins->op == GT_OP_CMP ? GT_ALU_CMP : GT_ALU_AND,
                          cg->s0, (int32_t)ins->ops[1].imm);
        } else {
            read_vreg(cg, ins->ops[1].id, cg->s1);
            if ((GtOp)ins->op == GT_OP_CMP) {
                gt_x64_alu_rr(cg->code, cg->mode, GT_ALU_CMP, cg->s0, cg->s1);
            } else {
                gt_x64_test_rr(cg->code, cg->mode, cg->s0, cg->s1);
            }
        }
        break;
    case GT_OP_JMP:
        gt_x64_jmp_rel32(cg->code, 0);
        add_fix(cg, (uint32_t)cg->code->len - 4, (uint32_t)ins->ops[0].id);
        break;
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
        if (ins->nops >= 1) {
            if (ins->ops[0].kind == GT_OK_VREG) {
                read_vreg(cg, ins->ops[0].id, GT_RAX);
            } else if (ins->ops[0].kind == GT_OK_IMM) {
                gt_x64_mov_ri(cg->code, cg->mode, GT_RAX, (uint64_t)ins->ops[0].imm);
            }
        }
        emit_epilogue(cg);
        break;
    case GT_OP_ARG: {
        uint32_t idx = (uint32_t)ins->ops[1].imm;
        if (!cg->abi->stack_args) {
            if (idx >= (uint32_t)cg->abi->n_arg_regs) {
                cg_error(cg, "arg 序号超出寄存器传参范围（%s）", "");
                return;
            }
            write_vreg(cg, ins->ops[0].id, cg->abi->arg_regs[idx]);
        } else {
            /* cdecl：第 i 个参数位于 [ebp+8+4*i] */
            GtMem m = off_mem(8 + (int32_t)(idx * 4));
            gt_x64_mov_r_m(cg->code, cg->mode, cg->s0, &m, 8);
            write_vreg(cg, ins->ops[0].id, cg->s0);
        }
        break;
    }
    case GT_OP_ADDR: {
        /* 取符号地址：64 位用 RIP 相对 LEA（PE/ELF 均为 REL32），32 位用绝对 imm32 */
        if (cg->mode == GT_X64_MODE_64) {
            GtMem rip = abs_mem();
            rip.rip = true;
            gt_x64_lea(cg->code, cg->mode, cg->s0, &rip);
            add_reloc(cg, (uint32_t)cg->code->len - 4, ins->ops[1].sym, GT_RELOC_REL32);
        } else {
            gt_x64_mov_ri(cg->code, cg->mode, cg->s0, 0);
            add_reloc(cg, (uint32_t)cg->code->len - 4, ins->ops[1].sym, GT_RELOC_ABS32);
        }
        write_vreg(cg, ins->ops[0].id, cg->s0);
        break;
    }
    case GT_OP_LOAD:
    case GT_OP_STORE:
        emit_load_store(cg, ins);
        break;
    case GT_OP_LEA:
        emit_lea(cg, ins);
        break;
    case GT_OP_TRAP:
        gt_buf_u8(cg->code, 0x0F);
        gt_buf_u8(cg->code, 0x0B);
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
    {
        uint32_t k;
        for (k = 0; k < cg->nfix; k++) {
            uint32_t label = cg->fix[k].label;
            int32_t disp;
            if (label >= cg->f->nblocks || cg->block_off[label] < 0) {
                cg_error(cg, "isel: 跳转目标 bb%d 未定义", "");
                return false;
            }
            disp = cg->block_off[label] - (int32_t)(cg->fix[k].disp_off + 4);
            memcpy(cg->code->data + cg->fix[k].disp_off, &disp, 4);
        }
    }
    return true;
}

GtObject *gt_codegen_build(const GtFunc *const *funcs, uint32_t nfuncs, const GtAbi *abi, char *err, size_t errcap) {
    GtObject *obj = gt_obj_new();
    uint32_t text_sec = gt_obj_add_section(obj, ".text", GT_SEC_TEXT, 16);
    uint32_t fi;

    if (!funcs || nfuncs == 0 || !abi) {
        if (err && errcap) snprintf(err, errcap, "codegen: 参数无效\n");
        gt_obj_free(obj);
        return NULL;
    }
    for (fi = 0; fi < nfuncs; fi++) {
        Cg cg;
        uint32_t off, k;
        memset(&cg, 0, sizeof(cg));
        cg.f = funcs[fi];
        cg.abi = abi;
        cg.obj = obj;
        cg.text_sec = text_sec;
        cg.mode = (abi->bits == 32) ? GT_X64_MODE_32 : GT_X64_MODE_64;
        if (abi->bits == 32) {
            /* EAX/ECX/EDX 不在分配池中，可安全作为暂存 */
            cg.s0 = GT_RAX;
            cg.s1 = GT_RCX;
        } else {
            cg.s0 = GT_R10;
            cg.s1 = GT_R11;
        }
        gt_lir_opt((GtFunc *)funcs[fi]);
        cg.code = gt_buf_new();
        gt_regalloc_plan(cg.f, abi, &cg.plan);
        cg.block_off = (int32_t *)gt_xmalloc(sizeof(int32_t) * (cg.f->nblocks ? cg.f->nblocks : 1));
        for (k = 0; k < cg.f->nblocks; k++) cg.block_off[k] = -1;

        if (!emit_function(&cg)) {
            if (err && errcap) snprintf(err, errcap, "codegen(%s): %s\n", cg.f->name, cg.emsg);
            free(cg.fix);
            free(cg.rel);
            free(cg.block_off);
            gt_buf_free(cg.code);
            gt_regalloc_free(&cg.plan);
            gt_obj_free(obj);
            return NULL;
        }
        off = gt_obj_reserve(obj, text_sec, (uint32_t)cg.code->len);
        gt_obj_write_bytes(obj, text_sec, off, cg.code->data, (uint32_t)cg.code->len);
        gt_obj_add_symbol(obj, cg.f->name, GT_SYM_GLOBAL, text_sec, off, NULL);
        for (k = 0; k < cg.nrel; k++) {
            gt_obj_add_reloc(obj, text_sec, off + cg.rel[k].off, cg.rel[k].kind, cg.rel[k].sym, 0);
        }
        free(cg.fix);
        free(cg.rel);
        free(cg.block_off);
        gt_buf_free(cg.code);
        gt_regalloc_free(&cg.plan);
    }
    return obj;
}

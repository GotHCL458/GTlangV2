#include "gt_codegen.h"

#include "gt_x64.h"

static uint32_t align_up(uint32_t v, uint32_t a) {
    return a ? ((v + a - 1) / a) * a : v;
}

static uint32_t max_vreg_id(const GtFunc *f, uint8_t *seen) {
    uint32_t i, j, max = 0;
    for (i = 0; i < f->ninsts; i++) {
        const GtInst *ins = &f->insts[i];
        for (j = 0; j < ins->nops; j++) {
            if (ins->ops[j].kind == GT_OK_VREG) {
                uint32_t id = (uint32_t)ins->ops[j].id;
                if (id + 1u > max) max = id + 1u;
                seen[id] = 1;
            }
        }
    }
    return max;
}

/* 循环活跃性修正：线性扫描不知道回边，会把“跨回边活跃”的虚拟寄存器
 * 与循环体里的临时值分到同一物理寄存器。这里做块级活跃性分析，
 * 对在回边目标块入口活跃的值把区间延长到函数末尾（保守但正确）。 */
static void extend_loop_carried(const GtFunc *f, uint32_t nvregs, int32_t *last) {
    uint32_t nb = f->nblocks, i, j;
    int32_t(*succ)[2];
    uint8_t *nsucc;
    uint8_t *live_in;
    uint8_t *use_b;
    uint8_t *def_b;
    uint8_t *header;
    uint32_t round;

    if (nb == 0 || nvregs == 0) return;
    succ = (int32_t(*)[2])gt_xcalloc(nb, sizeof(int32_t) * 2);
    nsucc = (uint8_t *)gt_xcalloc(nb, 1);
    use_b = (uint8_t *)gt_xcalloc((size_t)nb * nvregs, 1);
    def_b = (uint8_t *)gt_xcalloc((size_t)nb * nvregs, 1);
    live_in = (uint8_t *)gt_xcalloc((size_t)nb * nvregs, 1);
    header = (uint8_t *)gt_xcalloc(nb, 1);

    for (i = 0; i < nb; i++) {
        const GtBlock *b = &f->blocks[i];
        int32_t cur = b->first;
        int32_t last_inst = -1;
        succ[i][0] = -1;
        succ[i][1] = -1;
        while (cur >= 0) {
            const GtInst *ins = &f->insts[cur];
            bool defs = gt_op_defines_first((GtOp)ins->op);
            for (j = 0; j < ins->nops; j++) {
                const GtOperand *o = &ins->ops[j];
                if (o->kind != GT_OK_VREG || o->id < 0 || (uint32_t)o->id >= nvregs) continue;
                if (j == 0 && defs) def_b[(size_t)i * nvregs + (uint32_t)o->id] = 1;
                else use_b[(size_t)i * nvregs + (uint32_t)o->id] = 1;
            }
            if (gt_op_is_terminator((GtOp)ins->op)) last_inst = cur;
            cur = ins->next;
        }
        if (last_inst >= 0) {
            const GtInst *t = &f->insts[last_inst];
            if (t->op == GT_OP_JMP && t->nops >= 1) {
                succ[i][0] = t->ops[0].id;
                nsucc[i] = 1;
            } else if (t->op == GT_OP_JCC && t->nops >= 2) {
                succ[i][0] = t->ops[1].id;
                succ[i][1] = (i + 1 < nb) ? (int32_t)(i + 1) : -1;
                nsucc[i] = (succ[i][1] >= 0) ? 2 : 1;
            }
        } else if (i + 1 < nb) {
            succ[i][0] = (int32_t)(i + 1);
            nsucc[i] = 1;
        }
    }

    /* 回边目标（循环头） */
    for (i = 0; i < nb; i++) {
        uint32_t k;
        for (k = 0; k < nsucc[i]; k++) {
            int32_t t = succ[i][k];
            if (t >= 0 && (uint32_t)t <= i) header[t] = 1;
        }
    }

    /* 块级活跃性不动点 */
    for (round = 0; round < nb + 2; round++) {
        bool changed = false;
        for (i = nb; i > 0; i--) {
            uint32_t b = i - 1;
            uint32_t k;
            for (j = 0; j < nvregs; j++) {
                bool out = false;
                bool in;
                for (k = 0; k < nsucc[b]; k++) {
                    int32_t s = succ[b][k];
                    if (s >= 0 && live_in[(size_t)(uint32_t)s * nvregs + j]) out = true;
                }
                in = use_b[(size_t)b * nvregs + j] || (out && !def_b[(size_t)b * nvregs + j]);
                if (in != (bool)live_in[(size_t)b * nvregs + j]) {
                    live_in[(size_t)b * nvregs + j] = in ? 1 : 0;
                    changed = true;
                }
            }
        }
        if (!changed) break;
    }

    for (i = 0; i < nb; i++) {
        if (!header[i]) continue;
        for (j = 0; j < nvregs; j++) {
            if (live_in[(size_t)i * nvregs + j]) last[j] = 0x3fffffff;
        }
    }

    free(succ);
    free(nsucc);
    free(use_b);
    free(def_b);
    free(live_in);
    free(header);
}

void gt_regalloc_plan(const GtFunc *f, const GtAbi *abi, GtRegPlan *plan) {
    uint32_t nvregs, i, j;
    uint32_t idx = 0;
    int32_t *first = NULL;
    int32_t *last = NULL;
    uint8_t *assigned = NULL;
    uint8_t *seen = NULL;
    int32_t reg_last[8];
    uint8_t reg_used[8];
    uint32_t nspill = 0, nsaves = 0;

    memset(plan, 0, sizeof(*plan));
    if (!f) return;

    nvregs = max_vreg_id(f, seen = (uint8_t *)gt_xcalloc(f->vreg_count + 64u, 1));
    if (nvregs < f->vreg_count) nvregs = f->vreg_count;
    plan->nvregs = nvregs;
    plan->vreg_reg = (int32_t *)gt_xmalloc(sizeof(int32_t) * (nvregs ? nvregs : 1));
    plan->vreg_slot = (int32_t *)gt_xmalloc(sizeof(int32_t) * (nvregs ? nvregs : 1));
    first = (int32_t *)gt_xmalloc(sizeof(int32_t) * (nvregs ? nvregs : 1));
    last = (int32_t *)gt_xmalloc(sizeof(int32_t) * (nvregs ? nvregs : 1));
    assigned = (uint8_t *)gt_xcalloc(nvregs ? nvregs : 1, 1);
    for (i = 0; i < nvregs; i++) {
        plan->vreg_reg[i] = -1;
        plan->vreg_slot[i] = -1;
        first[i] = 0x7fffffff;
        last[i] = -1;
    }
    free(seen);

    /* 线性化：按块顺序、块内链序编号 */
    for (i = 0; i < f->nblocks; i++) {
        int32_t cur = f->blocks[i].first;
        while (cur >= 0) {
            const GtInst *ins = &f->insts[cur];
            for (j = 0; j < ins->nops; j++) {
                if (ins->ops[j].kind == GT_OK_VREG) {
                    uint32_t id = (uint32_t)ins->ops[j].id;
                    if ((int32_t)id < (int32_t)nvregs) {
                        if ((int32_t)idx < first[id]) first[id] = (int32_t)idx;
                        if ((int32_t)idx > last[id]) last[id] = (int32_t)idx;
                    }
                }
            }
            idx++;
            cur = ins->next;
        }
    }

    for (i = 0; i < (uint32_t)abi->n_callee_saved && i < 8; i++) {
        reg_last[i] = -1;
        reg_used[i] = 0;
    }

    /* 修正跨回边活跃区间，避免循环内的临时值复用同一个物理寄存器 */
    extend_loop_carried(f, nvregs, last);

    /* 线性扫描：按起始位置依次分配 callee-saved 寄存器，冲突则溢出到栈槽 */
    {
        uint32_t nassigned = 0;
        while (nassigned < nvregs) {
            uint32_t pick = 0xFFFFFFFFu;
            int32_t pick_first = 0x7fffffff;
            for (i = 0; i < nvregs; i++) {
                if (assigned[i] || last[i] < 0) continue;
                if (first[i] < pick_first) {
                    pick_first = first[i];
                    pick = i;
                }
            }
            if (pick == 0xFFFFFFFFu) break;
            assigned[pick] = 1;
            nassigned++;
            for (j = 0; j < (uint32_t)abi->n_callee_saved && j < 8; j++) {                if (reg_last[j] < pick_first) {
                    plan->vreg_reg[pick] = abi->callee_saved[j];
                    reg_last[j] = last[pick];
                    reg_used[j] = 1;
                    break;
                }
            }
            if (plan->vreg_reg[pick] < 0) {
                plan->vreg_slot[pick] = -(int32_t)(8 * (nspill + 1));
                nspill++;
            }
        }
    }

    plan->nspill = nspill;
    for (i = 0; i < (uint32_t)abi->n_callee_saved && i < 8; i++) {
        if (!reg_used[i]) continue;
        plan->save_reg[nsaves] = abi->callee_saved[i];
        plan->save_off[nsaves] = -(int32_t)(8 * (nspill + nsaves + 1));
        nsaves++;
    }
    plan->nsaves = nsaves;
    {
        uint32_t raw = 8u * (nspill + nsaves) + (uint32_t)abi->shadow_space;
        if (raw < 16) raw = 16;
        plan->frame_size = align_up(raw, 16);
    }

    free(first);
    free(last);
    free(assigned);
}

void gt_regalloc_free(GtRegPlan *plan) {
    if (!plan) return;
    free(plan->vreg_reg);
    free(plan->vreg_slot);
    plan->vreg_reg = NULL;
    plan->vreg_slot = NULL;
}

int32_t gt_regalloc_vreg_off(const GtRegPlan *plan, int32_t vreg) {
    if (!plan || vreg < 0 || (uint32_t)vreg >= plan->nvregs) return 0;
    return plan->vreg_slot[vreg];
}

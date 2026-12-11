#include "gt_codegen.h"

static uint32_t align_up(uint32_t v, uint32_t a) {
    return a ? ((v + a - 1) / a) * a : v;
}

static uint32_t max_vreg(const GtFunc *f) {
    uint32_t i, j, max = 0;
    for (i = 0; i < f->ninsts; i++) {
        const GtInst *ins = &f->insts[i];
        for (j = 0; j < ins->nops; j++) {
            if (ins->ops[j].kind == GT_OK_VREG) {
                uint32_t id = (uint32_t)ins->ops[j].id;
                if (id + 1u > max) max = id + 1u;
            }
        }
    }
    return max;
}

void gt_regalloc_plan(const GtFunc *f, GtRegPlan *plan) {
    uint32_t slots;
    memset(plan, 0, sizeof(*plan));
    if (!f) return;
    slots = max_vreg(f);
    if (slots < f->vreg_count) slots = f->vreg_count;
    plan->nslots = slots;
    /* Win64：调用者必须为被调函数预留 32 字节影子空间 */
    plan->shadow_space = 32;
    {
        uint32_t raw = slots * 8u + plan->shadow_space;
        if (raw < 16) raw = 16;
        plan->frame_size = align_up(raw, 16);
    }
}

int32_t gt_regalloc_slot_off(const GtRegPlan *plan, int32_t vreg) {
    GT_UNUSED(plan);
    /* 栈槽从 rbp-8 开始向下：slot(id) = -(8 * (id + 1)) */
    return -(int32_t)(8 * ((uint32_t)vreg + 1u));
}

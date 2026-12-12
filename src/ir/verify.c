#include "gt_ir.h"

#include <stdarg.h>

static void set_err(GtVerifyError *err, GtVerifyCode code, uint32_t block, uint32_t inst, const char *fmt, ...) {
    va_list ap;
    if (!err) return;
    err->code = code;
    err->block = block;
    err->inst = inst;
    va_start(ap, fmt);
    vsnprintf(err->msg, sizeof(err->msg), fmt, ap);
    va_end(ap);
}

const char *gt_verify_code_name(GtVerifyCode code) {
    switch (code) {
    case GT_VERIFY_OK: return "ok";
    case GT_VERIFY_BAD_LABEL: return "bad-label";
    case GT_VERIFY_USE_BEFORE_DEF: return "use-before-def";
    case GT_VERIFY_NO_TERMINATOR: return "no-terminator";
    case GT_VERIFY_INST_AFTER_TERMINATOR: return "inst-after-terminator";
    case GT_VERIFY_CALL_WITHOUT_SAFEPOINT: return "call-without-safepoint";
    case GT_VERIFY_FRAME_UNALIGNED: return "frame-unaligned";
    case GT_VERIFY_BAD_OPERAND: return "bad-operand";
    case GT_VERIFY_TOO_MANY_OPERANDS: return "too-many-operands";
    default: return "unknown";
    }
}

static void max_vreg(const GtFunc *f, uint32_t *out) {
    uint32_t i, j;
    uint32_t max = 0;
    for (i = 0; i < f->ninsts; i++) {
        const GtInst *ins = &f->insts[i];
        for (j = 0; j < ins->nops; j++) {
            if (ins->ops[j].kind == GT_OK_VREG) {
                uint32_t id = (uint32_t)ins->ops[j].id;
                if (id + 1u > max) max = id + 1u;
            }
        }
    }
    *out = max;
}

bool gt_ir_verify(const GtFunc *f, GtVerifyError *err) {
    uint32_t nvregs = 0;
    uint8_t *defined = NULL;
    uint32_t bi;
    bool ok = true;

    if (err) {
        err->code = GT_VERIFY_OK;
        err->block = 0;
        err->inst = 0;
        err->msg[0] = '\0';
    }
    if (!f) return false;

    if (f->frame_size % 16u != 0) {
        set_err(err, GT_VERIFY_FRAME_UNALIGNED, 0, 0, "frame_size=%u 未按 16 字节对齐", f->frame_size);
        return false;
    }

    max_vreg(f, &nvregs);
    defined = (uint8_t *)gt_xcalloc(nvregs ? nvregs : 1, 1);
    {
        uint32_t p;
        for (p = 0; p < f->nparams && p < nvregs; p++) defined[p] = 1;
    }

    for (bi = 0; bi < f->nblocks && ok; bi++) {
        const GtBlock *b = &f->blocks[bi];
        int32_t cur = b->first;
        bool saw_sp = false;
        bool terminated = false;

        while (cur >= 0) {
            const GtInst *ins = &f->insts[cur];
            uint32_t i;
            if (ins->nops > 8) {
                set_err(err, GT_VERIFY_TOO_MANY_OPERANDS, bi, (uint32_t)cur, "操作数数量 %u 超过 8", ins->nops);
                ok = false;
                break;
            }
            if (terminated) {
                set_err(err, GT_VERIFY_INST_AFTER_TERMINATOR, bi, (uint32_t)cur, "%s 出现在终结指令之后",
                        gt_op_name((GtOp)ins->op));
                ok = false;
                break;
            }
            if (ins->op >= GT_OP__COUNT) {
                set_err(err, GT_VERIFY_BAD_OPERAND, bi, (uint32_t)cur, "未知操作码 %u", ins->op);
                ok = false;
                break;
            }

            for (i = 0; i < ins->nops; i++) {
                const GtOperand *op = &ins->ops[i];
                if (op->kind == GT_OK_LABEL) {
                    if (op->id < 0 || (uint32_t)op->id >= f->nblocks) {
                        set_err(err, GT_VERIFY_BAD_LABEL, bi, (uint32_t)cur, "标签 bb%d 不存在", op->id);
                        ok = false;
                    }
                }
            }
            if (!ok) break;

            if ((GtOp)ins->op == GT_OP_SAFEPOINT) saw_sp = true;
            if (((GtOp)ins->op == GT_OP_CALL || (GtOp)ins->op == GT_OP_CALLI) && !saw_sp) {
                set_err(err, GT_VERIFY_CALL_WITHOUT_SAFEPOINT, bi, (uint32_t)cur, "call 之前缺少 safepoint");
                ok = false;
                break;
            }

            /* 定义/使用检查 */
            for (i = 0; i < ins->nops; i++) {
                const GtOperand *op = &ins->ops[i];
                if (op->kind != GT_OK_VREG) continue;
                if (i == 0 && gt_op_defines_first((GtOp)ins->op)) continue;
                if ((uint32_t)op->id >= nvregs || !defined[op->id]) {
                    set_err(err, GT_VERIFY_USE_BEFORE_DEF, bi, (uint32_t)cur, "%%%d 使用前未定义", op->id);
                    ok = false;
                    break;
                }
            }
            if (!ok) break;

            if (ins->nops > 0 && gt_op_defines_first((GtOp)ins->op) && ins->ops[0].kind == GT_OK_VREG) {
                if ((uint32_t)ins->ops[0].id < nvregs) defined[ins->ops[0].id] = 1;
            }

            if (gt_op_is_terminator((GtOp)ins->op)) terminated = true;
            cur = ins->next;
        }

        if (ok && !terminated) {
            set_err(err, GT_VERIFY_NO_TERMINATOR, bi, (uint32_t)(b->last < 0 ? 0 : b->last), "基本块 bb%u 缺少终结指令",
                    bi);
            ok = false;
        }
    }

    free(defined);
    return ok;
}

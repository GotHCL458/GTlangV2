#include "gt_ir.h"

#include <stdarg.h>

static void fmt_reg(char *out, size_t cap, int reg, bool bits64) {
    static const char *const r64[16] = {"rax", "rcx", "rdx", "rbx", "rsp", "rbp", "rsi", "rdi",
                                        "r8",  "r9",  "r10", "r11", "r12", "r13", "r14", "r15"};
    static const char *const r32[16] = {"eax", "ecx", "edx", "ebx", "esp", "ebp", "esi", "edi",
                                        "r8d", "r9d", "r10d", "r11d", "r12d", "r13d", "r14d", "r15d"};
    if (reg < 0 || reg > 15) {
        snprintf(out, cap, "r?%d", reg);
        return;
    }
    snprintf(out, cap, "%s", bits64 ? r64[reg] : r32[reg]);
}

static void fmt_operand(const GtOperand *op, bool bits64, char *out, size_t cap) {
    char a[32], b[32];
    switch (op->kind) {
    case GT_OK_VREG:
        snprintf(out, cap, "%%%d", op->id);
        break;
    case GT_OK_IMM:
        snprintf(out, cap, "#%lld", (long long)op->imm);
        break;
    case GT_OK_LABEL:
        snprintf(out, cap, "bb%d", op->id);
        break;
    case GT_OK_SYM:
        snprintf(out, cap, "sym:%s", op->sym ? op->sym : "?");
        break;
    case GT_OK_MEM:
        fmt_reg(a, sizeof(a), op->id, bits64);
        if (op->index >= 0) {
            fmt_reg(b, sizeof(b), op->index, bits64);
            snprintf(out, cap, "[%s+%s*%d%+d]", a, b, op->scale <= 0 ? 1 : op->scale, op->disp);
        } else if (op->id >= 0) {
            snprintf(out, cap, "[%s%+d]", a, op->disp);
        } else {
            snprintf(out, cap, "disp=%d", op->disp);
        }
        break;
    default:
        snprintf(out, cap, "-");
        break;
    }
}

void gt_ir_dump(const GtFunc *f, FILE *out) {
    uint32_t bi;
    if (!f) {
        fputs("<null func>\n", out);
        return;
    }
    fprintf(out, "func %s (bits=%u, frame=%u, spill=%u, params=%u, vregs=%u)\n", f->name, (unsigned)f->bits,
            f->frame_size, f->nspill, f->nparams, f->vreg_count);
    for (bi = 0; bi < f->nblocks; bi++) {
        const GtBlock *blk = &f->blocks[bi];
        int32_t cur = blk->first;
        fprintf(out, "  bb%u:\n", blk->id);
        while (cur >= 0) {
            const GtInst *ins = &f->insts[cur];
            char buf[4][96];
            uint32_t i;
            fprintf(out, "    ");
            if (gt_op_defines_first((GtOp)ins->op) && ins->nops > 0 && ins->ops[0].kind == GT_OK_VREG) {
                fmt_operand(&ins->ops[0], f->bits == 64, buf[0], sizeof(buf[0]));
                fprintf(out, "%s = ", buf[0]);
                for (i = 1; i < ins->nops; i++) {
                    fmt_operand(&ins->ops[i], f->bits == 64, buf[i], sizeof(buf[i]));
                    fprintf(out, "%s%s", i > 1 ? ", " : "", buf[i]);
                }
                fprintf(out, "%s\n", gt_op_name((GtOp)ins->op));
            } else {
                fprintf(out, "%s", gt_op_name((GtOp)ins->op));
                for (i = 0; i < ins->nops; i++) {
                    fmt_operand(&ins->ops[i], f->bits == 64, buf[i < 4 ? i : 3], sizeof(buf[0]));
                    fprintf(out, "%s%s", i == 0 ? " " : ", ", buf[i < 4 ? i : 3]);
                }
                fputc('\n', out);
            }
            cur = ins->next;
        }
    }
}

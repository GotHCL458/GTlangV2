#include "gt_codegen.h"

/* B2 冒烟：纯 LIR 程序 → isel/regalloc → COFF/PE。
 * 计算 40 + 2 并作为 ExitProcess 的退出码，Windows 可直接用 $? 校验。 */
int gt_demo_isel_pe(const char *out_path, char *err, size_t errcap) {
    GtFunc *f = gt_func_new("main", 64);
    uint32_t bb = gt_block_new(f);
    GtOperand ops[4];
    const GtFunc *list[1];
    GtObject *obj;
    int rc;

    ops[0] = gt_op_vreg(0, 8);
    ops[1] = gt_op_imm(40, 8);
    gt_inst_new(f, bb, GT_OP_MOV, ops, 2);

    ops[0] = gt_op_vreg(1, 8);
    ops[1] = gt_op_imm(2, 8);
    gt_inst_new(f, bb, GT_OP_MOV, ops, 2);

    ops[0] = gt_op_vreg(2, 8);
    ops[1] = gt_op_vreg(0, 8);
    ops[2] = gt_op_vreg(1, 8);
    gt_inst_new(f, bb, GT_OP_ADD, ops, 3);

    gt_inst_new(f, bb, GT_OP_SAFEPOINT, NULL, 0);

    ops[0] = gt_op_none();
    ops[1] = gt_op_sym("__imp_ExitProcess", 8);
    ops[2] = gt_op_vreg(2, 8);
    gt_inst_new(f, bb, GT_OP_CALL, ops, 3);

    gt_inst_new(f, bb, GT_OP_RET, NULL, 0);
    f->vreg_count = 3;

    list[0] = f;
    obj = gt_codegen_build(list, 1, err, errcap);
    if (!obj) {
        gt_func_free(f);
        return -1;
    }
    gt_obj_add_symbol(obj, "__imp_ExitProcess", GT_SYM_IMPORT, 0, 0, "kernel32.dll");
    rc = gt_pe_link(obj, out_path, "main", err, errcap);
    gt_obj_free(obj);
    gt_func_free(f);
    return rc;
}

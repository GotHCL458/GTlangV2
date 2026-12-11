#include "gt_codegen.h"

/* C 互操作冒烟：GTLang 侧 LIR 调用 C 侧 gt_add(40, 2)，结果作为退出码。
 * C 目标文件由内嵌 TCC 编译产出（gtc cc -c），经读入/合并后由自带链接器链接。 */
int gt_demo_cinterop(const char *target_id, const char *c_object, const char *out_path, char *err, size_t errcap) {
    bool win = !(target_id && strstr(target_id, "linux"));
    const GtAbi *abi = win ? gt_abi_win64() : gt_abi_sysv64();
    GtFunc *f;
    uint32_t bb;
    GtOperand ops[4];
    const GtFunc *list[1];
    GtObject *obj;
    GtObject *cobj;
    int rc = -1;

    if (!c_object) {
        if (err && errcap) snprintf(err, errcap, "cinterop: 缺少 C 目标文件\n");
        return -1;
    }

    f = gt_func_new("main", 64);
    bb = gt_block_new(f);

    ops[0] = gt_op_vreg(0, 8);
    ops[1] = gt_op_imm(40, 8);
    gt_inst_new(f, bb, GT_OP_MOV, ops, 2);

    ops[0] = gt_op_vreg(1, 8);
    ops[1] = gt_op_imm(2, 8);
    gt_inst_new(f, bb, GT_OP_MOV, ops, 2);

    gt_inst_new(f, bb, GT_OP_SAFEPOINT, NULL, 0);

    /* %2 = gt_add(%0, %1) */
    ops[0] = gt_op_vreg(2, 8);
    ops[1] = gt_op_sym("gt_add", 8);
    ops[2] = gt_op_vreg(0, 8);
    ops[3] = gt_op_vreg(1, 8);
    gt_inst_new(f, bb, GT_OP_CALL, ops, 4);

    gt_inst_new(f, bb, GT_OP_SAFEPOINT, NULL, 0);

    /* __gt_exit(%2) */
    ops[0] = gt_op_none();
    ops[1] = gt_op_sym("__gt_exit", 8);
    ops[2] = gt_op_vreg(2, 8);
    gt_inst_new(f, bb, GT_OP_CALL, ops, 3);

    gt_inst_new(f, bb, GT_OP_RET, NULL, 0);
    f->vreg_count = 3;

    list[0] = f;
    obj = gt_codegen_build(list, 1, abi, err, errcap);
    if (!obj) {
        gt_func_free(f);
        return -1;
    }

    cobj = gt_obj_read(c_object, err, errcap);
    if (!cobj) {
        gt_obj_free(obj);
        gt_func_free(f);
        return -1;
    }
    if (gt_obj_merge(obj, cobj, err, errcap) != 0) {
        gt_obj_free(cobj);
        gt_obj_free(obj);
        gt_func_free(f);
        return -1;
    }
    gt_obj_free(cobj);

    gt_rt_add_exit(obj, abi);
    rc = win ? gt_pe_link(obj, out_path, "main", err, errcap) : gt_elf_link(obj, out_path, "main", err, errcap);
    gt_obj_free(obj);
    gt_func_free(f);
    return rc;
}

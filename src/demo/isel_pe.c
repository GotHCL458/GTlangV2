#include "gt_codegen.h"

/* B2/B3 冒烟：纯 LIR 程序 → isel/regalloc → COFF/PE 或 ELF。
 * 计算 40 + 2 并作为 __gt_exit 的退出码，两个平台都可用 $? 校验。 */
int gt_demo_isel(const char *target_id, const char *out_path, char *err, size_t errcap) {
    const GtAbi *abi = gt_abi_for_target(target_id);
    bool is_linux = (abi->kind == GT_ABI_SYSV64 || abi->kind == GT_ABI_SYSV32);
    bool bits32 = (abi->bits == 32);
    GtFunc *f = gt_func_new("main", abi->bits);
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
    gt_rt_add_exit(obj, abi);
    if (bits32) {
        rc = is_linux ? gt_elf_link32(obj, out_path, "main", err, errcap)
                      : gt_pe_link32(obj, out_path, "main", err, errcap);
    } else {
        rc = is_linux ? gt_elf_link(obj, out_path, "main", err, errcap)
                      : gt_pe_link(obj, out_path, "main", err, errcap);
    }
    gt_obj_free(obj);
    gt_func_free(f);
    return rc;
}

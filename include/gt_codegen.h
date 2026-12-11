#ifndef GT_CODEGEN_H
#define GT_CODEGEN_H

#include "gt_ir.h"
#include "gt_obj.h"

/* 寄存器分配结果：B2 采用"全部溢出到栈槽"的正确性版本 */
typedef struct GtRegPlan {
    uint32_t nslots;       /* 虚拟寄存器槽数量 */
    uint32_t shadow_space; /* Win64 影子空间（32）；SysV 为 0 */
    uint32_t frame_size;   /* 16B 对齐后的栈帧大小（不含 push rbp） */
} GtRegPlan;

void gt_regalloc_plan(const GtFunc *f, GtRegPlan *plan);
int32_t gt_regalloc_slot_off(const GtRegPlan *plan, int32_t vreg);

/* 把若干 LIR 函数编译进一个对象文件的 .text，返回对象（失败返回 NULL） */
GtObject *gt_codegen_build(const GtFunc *const *funcs, uint32_t nfuncs, char *err, size_t errcap);

/* B2 冒烟：LIR 程序（40+2 → ExitProcess(42)）经 isel/regalloc + PE 链接 */
int gt_demo_isel_pe(const char *out_path, char *err, size_t errcap);

#endif /* GT_CODEGEN_H */

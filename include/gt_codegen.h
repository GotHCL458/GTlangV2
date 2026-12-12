#ifndef GT_CODEGEN_H
#define GT_CODEGEN_H

#include "gt_abi.h"
#include "gt_ir.h"
#include "gt_obj.h"

/* 寄存器分配结果：线性扫描（按函数内活跃区间），未分配到的虚拟寄存器落栈槽 */
typedef struct GtRegPlan {
    uint32_t nvregs;
    uint32_t nspill;
    uint32_t nsaves;
    uint32_t frame_size; /* 16B 对齐（不含 push rbp） */
    int32_t *vreg_reg;   /* nvregs 项：物理寄存器编号，-1 表示溢出 */
    int32_t *vreg_slot;  /* nvregs 项：溢出槽偏移（相对 rbp），-1 表示无槽 */
    int32_t save_reg[8];
    int32_t save_off[8];
} GtRegPlan;

void gt_regalloc_plan(const GtFunc *f, const GtAbi *abi, GtRegPlan *plan);
void gt_regalloc_free(GtRegPlan *plan);
int32_t gt_regalloc_vreg_off(const GtRegPlan *plan, int32_t vreg);

/* 把若干 LIR 函数编译进对象文件的 .text（按目标 ABI） */
GtObject *gt_codegen_build(const GtFunc *const *funcs, uint32_t nfuncs, const GtAbi *abi, char *err, size_t errcap);

/* B2/B3 冒烟：LIR（40+2 → __gt_exit(42)）经 isel/regalloc 链接为 PE 或 ELF */
int gt_demo_isel(const char *target_id, const char *out_path, char *err, size_t errcap);

/* 互操作冒烟：LIR 调用内嵌 TCC 编译出的 C 函数 gt_add(40,2) → __gt_exit(42) */
int gt_demo_cinterop(const char *target_id, const char *c_object, const char *out_path, char *err, size_t errcap);

/* 内建最小运行时：追加 __gt_exit（Win64 走 ExitProcess 导入；SysV 走 exit 系统调用） */
void gt_rt_add_exit(GtObject *obj, const GtAbi *abi);

/* PE 启动壳：__gt_start 调用 entry 并把返回值传给 ExitProcess。
 * （静态 ELF 由链接器自带的 _start 负责，无需调用本函数。） */
void gt_rt_add_start(GtObject *obj, const GtAbi *abi, const char *entry);

/* 输出运行时：__gt_write / __gt_puts / __gt_puti（随目标 ABI 生成） */
void gt_rt_add_puts(GtObject *obj, const GtAbi *abi);
/* 仅生成 __gt_write（纯 C 后端由 C 运行时提供 puts/puti/putf） */
void gt_rt_add_write(GtObject *obj, const GtAbi *abi);

/* 浮点运行时（仅 64 位目标）：算术/比较/转换/put 格式化 */
void gt_rt_add_floats(GtObject *obj, const GtAbi *abi);

#endif /* GT_CODEGEN_H */

#include "gt_front.h"

#include "gt_ast.h"
#include "gt_diag.h"
#include "gt_ir.h"
#include "gt_x64.h"

#include <stdarg.h>

/* 语义检查 + 降级到 LIR（i64/bool/void 子集） */

typedef struct Var {
    char *name;
    int32_t vreg;
    uint8_t ty;
    uint8_t mut;
} Var;

typedef struct Scope {
    Var *vars;
    uint32_t n;
    uint32_t cap;
} Scope;

typedef struct FnSig {
    char *name;
    uint8_t ret;
    uint32_t nparams;
    uint8_t *ptypes;
} FnSig;

typedef struct ConstDef {
    char *name;
    int64_t value;
    uint8_t ty;
} ConstDef;

/* 前向标签修正：循环的 step/end 块要在循环体之后创建（保证代码布局与
 * fallthrough 一致），因此 break/continue/条件跳转先记录待补丁。 */
typedef struct PLabel {
    uint32_t inst;
    uint8_t which; /* 0 = ops[0]（JMP），1 = ops[1]（JCC） */
} PLabel;

typedef struct PList {
    PLabel *items;
    uint32_t n, cap;
} PList;

typedef struct Lo {
    const char *srcname;
    GtFunc *f;
    Scope *scopes;
    uint32_t nscope, scap;
    int32_t next_vreg;
    int errors;
    uint32_t cur_block;
    int cur_term;
    uint32_t brk[32], cont[32];
    PList pl_brk[32], pl_cont[32];
    int nloops;
    FnSig *sigs;
    uint32_t nsig;
    ConstDef *consts;
    uint32_t nconst;
    uint8_t ret_ty;
    uint8_t has_ret_ann;
    int in_func;
} Lo;

static const char *ty_name(uint8_t t) {
    switch ((AstType)t) {
    case ATY_I64: return "i64";
    case ATY_BOOL: return "bool";
    case ATY_STR: return "str";
    case ATY_VOID: return "void";
    case ATY_UNKNOWN: return "未知";
    default: return "不支持的类型";
    }
}

/* ---------------- 字符串字面量池 ---------------- */

typedef struct StrEnt {
    char *name;
    char *data;
    uint32_t len;
} StrEnt;

static StrEnt *g_str;
static uint32_t g_nstr, g_capstr;

static void reset_strs(void) {
    uint32_t i;
    for (i = 0; i < g_nstr; i++) {
        free(g_str[i].name);
        free(g_str[i].data);
    }
    free(g_str);
    g_str = NULL;
    g_nstr = g_capstr = 0;
}

static const char *str_intern(const char *s, uint32_t len) {
    uint32_t i;
    char nm[32];
    for (i = 0; i < g_nstr; i++) {
        if (g_str[i].len == len && (len == 0 || memcmp(g_str[i].data, s, len) == 0)) return g_str[i].name;
    }
    if (g_nstr == g_capstr) {
        g_capstr = g_capstr ? g_capstr * 2 : 8;
        g_str = (StrEnt *)gt_xrealloc(g_str, g_capstr * sizeof(StrEnt));
    }
    snprintf(nm, sizeof(nm), "__gt_s%u", g_nstr);
    g_str[g_nstr].name = gt_xstrdup(nm);
    g_str[g_nstr].data = (char *)gt_xmalloc(len ? len : 1);
    if (len) memcpy(g_str[g_nstr].data, s, len);
    g_str[g_nstr].len = len;
    return g_str[g_nstr++].name;
}

uint32_t gt_front_string_count(void) { return g_nstr; }

const GtStrLit *gt_front_string_at(uint32_t i) {
    static GtStrLit v;
    if (i >= g_nstr) return NULL;
    v.name = g_str[i].name;
    v.data = g_str[i].data;
    v.len = g_str[i].len;
    return &v;
}

static void lerr(Lo *lo, uint16_t line, uint16_t col, const char *code, const char *fmt, ...) {
    char msg[400];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);
    gt_diag(GT_DIAG_ERROR, "%s:%u:%u: %s: %s", lo->srcname, (unsigned)line, (unsigned)col, code, msg);
    lo->errors++;
}

/* ---------------- LIR 发射 ---------------- */

static int32_t new_vreg(Lo *lo) { return lo->next_vreg++; }

static uint32_t mkblock(Lo *lo) { return gt_block_new(lo->f); }

static void gb(Lo *lo, uint32_t b) {
    lo->cur_block = b;
    lo->cur_term = 0;
}

static void emit(Lo *lo, GtOp op, GtOperand *ops, uint32_t nops) {
    if (lo->cur_term) return;
    gt_inst_new(lo->f, lo->cur_block, op, ops, nops);
}

static void emit_move_imm(Lo *lo, int32_t dst, int64_t v) {
    GtOperand ops[2];
    ops[0] = gt_op_vreg(dst, 8);
    ops[1] = gt_op_imm(v, 8);
    emit(lo, GT_OP_MOV, ops, 2);
}

static void emit_move(Lo *lo, int32_t dst, int32_t src) {
    GtOperand ops[2];
    ops[0] = gt_op_vreg(dst, 8);
    ops[1] = gt_op_vreg(src, 8);
    emit(lo, GT_OP_MOV, ops, 2);
}

static void emit_bin(Lo *lo, GtOp op, int32_t dst, int32_t a, int32_t b) {
    GtOperand ops[3];
    ops[0] = gt_op_vreg(dst, 8);
    ops[1] = gt_op_vreg(a, 8);
    ops[2] = gt_op_vreg(b, 8);
    emit(lo, op, ops, 3);
}

static void emit_cmp_zero(Lo *lo, int32_t v) {
    GtOperand ops[2];
    ops[0] = gt_op_vreg(v, 8);
    ops[1] = gt_op_imm(0, 8);
    emit(lo, GT_OP_CMP, ops, 2);
}

static void emit_jmp(Lo *lo, uint32_t target) {
    GtOperand ops[1];
    ops[0] = gt_op_label(target);
    emit(lo, GT_OP_JMP, ops, 1);
    lo->cur_term = 1;
}

static uint32_t emit_raw(Lo *lo, GtOp op, GtOperand *ops, uint32_t nops) {
    if (lo->cur_term) return 0xFFFFFFFFu;
    return gt_inst_new(lo->f, lo->cur_block, op, ops, nops);
}

static void plist_add(PList *pl, uint32_t inst, uint8_t which) {
    if (inst == 0xFFFFFFFFu) return;
    if (pl->n == pl->cap) {
        pl->cap = pl->cap ? pl->cap * 2 : 8;
        pl->items = (PLabel *)gt_xrealloc(pl->items, pl->cap * sizeof(PLabel));
    }
    pl->items[pl->n].inst = inst;
    pl->items[pl->n].which = which;
    pl->n++;
}

static void plist_patch(Lo *lo, PList *pl, uint32_t target) {
    uint32_t i;
    for (i = 0; i < pl->n; i++) {
        lo->f->insts[pl->items[i].inst].ops[pl->items[i].which].id = (int32_t)target;
    }
    free(pl->items);
    pl->items = NULL;
    pl->n = pl->cap = 0;
}

static void emit_jmp_pending(Lo *lo, PList *pl) {
    GtOperand ops[1];
    uint32_t idx;
    ops[0] = gt_op_label(0);
    idx = emit_raw(lo, GT_OP_JMP, ops, 1);
    plist_add(pl, idx, 0);
    lo->cur_term = 1;
}

static void emit_jcc_pending(Lo *lo, GtCond cc, int32_t cond_vreg, PList *pl) {
    GtOperand ops[2];
    uint32_t idx;
    emit_cmp_zero(lo, cond_vreg);
    ops[0] = gt_op_imm((int64_t)cc, 8);
    ops[1] = gt_op_label(0);
    idx = emit_raw(lo, GT_OP_JCC, ops, 2);
    plist_add(pl, idx, 1);
    lo->cur_term = 1;
}

static void emit_ret(Lo *lo, int32_t vreg /* -1 = 返回 0 */) {
    GtOperand ops[1];
    if (vreg < 0) ops[0] = gt_op_imm(0, 8);
    else ops[0] = gt_op_vreg(vreg, 8);
    emit(lo, GT_OP_RET, ops, 1);
    lo->cur_term = 1;
}

/* ---------------- 作用域 ---------------- */

static void push_scope(Lo *lo) {
    if (lo->nscope == lo->scap) {
        lo->scap = lo->scap ? lo->scap * 2 : 8;
        lo->scopes = (Scope *)gt_xrealloc(lo->scopes, lo->scap * sizeof(Scope));
    }
    memset(&lo->scopes[lo->nscope++], 0, sizeof(Scope));
}

static void pop_scope(Lo *lo) {
    Scope *s;
    uint32_t i;
    if (lo->nscope == 0) return;
    s = &lo->scopes[--lo->nscope];
    for (i = 0; i < s->n; i++) free(s->vars[i].name);
    free(s->vars);
    memset(s, 0, sizeof(*s));
}

static Var *lookup_var(Lo *lo, const char *name) {
    uint32_t i;
    for (i = lo->nscope; i > 0; i--) {
        Scope *s = &lo->scopes[i - 1];
        uint32_t k;
        for (k = 0; k < s->n; k++) {
            if (strcmp(s->vars[k].name, name) == 0) return &s->vars[k];
        }
    }
    return NULL;
}

static void declare_var(Lo *lo, const char *name, int32_t vreg, uint8_t ty, uint8_t mut) {
    Scope *s;
    uint32_t i;
    if (lo->nscope == 0) push_scope(lo);
    s = &lo->scopes[lo->nscope - 1];
    for (i = 0; i < s->n; i++) {
        if (strcmp(s->vars[i].name, name) == 0) {
            s->vars[i].vreg = vreg;
            s->vars[i].ty = ty;
            s->vars[i].mut = mut;
            return;
        }
    }
    if (s->n == s->cap) {
        s->cap = s->cap ? s->cap * 2 : 8;
        s->vars = (Var *)gt_xrealloc(s->vars, s->cap * sizeof(Var));
    }
    s->vars[s->n].name = gt_xstrdup(name);
    s->vars[s->n].vreg = vreg;
    s->vars[s->n].ty = ty;
    s->vars[s->n].mut = mut;
    s->n++;
}

static FnSig *find_sig(Lo *lo, const char *name) {
    uint32_t i;
    for (i = 0; i < lo->nsig; i++) {
        if (strcmp(lo->sigs[i].name, name) == 0) return &lo->sigs[i];
    }
    return NULL;
}

static bool find_const(Lo *lo, const char *name, ConstDef *out) {
    uint32_t i;
    for (i = 0; i < lo->nconst; i++) {
        if (strcmp(lo->consts[i].name, name) == 0) {
            *out = lo->consts[i];
            return true;
        }
    }
    return false;
}

/* ---------------- 常量求值 ---------------- */

static bool eval_const(Lo *lo, const AstExpr *e, int64_t *out, uint8_t *ty) {
    int64_t a, b;
    uint8_t ta, tb;
    if (!e) return false;
    switch ((AstExprKind)e->kind) {
    case AX_INT:
        *out = e->u.ival;
        *ty = ATY_I64;
        return true;
    case AX_BOOL:
        *out = e->u.ival ? 1 : 0;
        *ty = ATY_BOOL;
        return true;
    case AX_IDENT: {
        ConstDef c;
        if (!find_const(lo, e->u.ident.name, &c)) return false;
        *out = c.value;
        *ty = c.ty;
        return true;
    }
    case AX_UNARY:
        if (!eval_const(lo, e->u.un.sub, &a, &ta)) return false;
        if (e->u.un.op == AU_NEG && ta == ATY_I64) {
            *out = (int64_t)(0 - (uint64_t)a);
            *ty = ATY_I64;
            return true;
        }
        if (e->u.un.op == AU_BNOT && ta == ATY_I64) {
            *out = (int64_t)~(uint64_t)a;
            *ty = ATY_I64;
            return true;
        }
        if (e->u.un.op == AU_NOT && ta == ATY_BOOL) {
            *out = a ? 0 : 1;
            *ty = ATY_BOOL;
            return true;
        }
        return false;
    case AX_BINARY:
        if (!eval_const(lo, e->u.bin.l, &a, &ta)) return false;
        if (!eval_const(lo, e->u.bin.r, &b, &tb)) return false;
        if (ta != tb) return false;
        switch ((AstBinOp)e->u.bin.op) {
        case AB_ADD: *out = (int64_t)((uint64_t)a + (uint64_t)b); *ty = ATY_I64; return true;
        case AB_SUB: *out = (int64_t)((uint64_t)a - (uint64_t)b); *ty = ATY_I64; return true;
        case AB_MUL: *out = (int64_t)((uint64_t)a * (uint64_t)b); *ty = ATY_I64; return true;
        case AB_DIV:
        case AB_IDIV:
            if (b == 0 || (a == INT64_MIN && b == -1)) return false;
            *out = a / b;
            *ty = ATY_I64;
            return true;
        case AB_MOD:
            if (b == 0) return false;
            *out = a % b;
            *ty = ATY_I64;
            return true;
        case AB_SHL: *out = (int64_t)((uint64_t)a << ((uint64_t)b & 63u)); *ty = ATY_I64; return true;
        case AB_SHR: *out = (int64_t)((uint64_t)a >> ((uint64_t)b & 63u)); *ty = ATY_I64; return true;
        case AB_BAND: *out = (int64_t)((uint64_t)a & (uint64_t)b); *ty = ATY_I64; return true;
        case AB_BOR: *out = (int64_t)((uint64_t)a | (uint64_t)b); *ty = ATY_I64; return true;
        case AB_BXOR: *out = (int64_t)((uint64_t)a ^ (uint64_t)b); *ty = ATY_I64; return true;
        case AB_EQ: *out = a == b; *ty = ATY_BOOL; return true;
        case AB_NE: *out = a != b; *ty = ATY_BOOL; return true;
        case AB_LT: *out = a < b; *ty = ATY_BOOL; return true;
        case AB_LE: *out = a <= b; *ty = ATY_BOOL; return true;
        case AB_GT: *out = a > b; *ty = ATY_BOOL; return true;
        case AB_GE: *out = a >= b; *ty = ATY_BOOL; return true;
        default: return false; /* && / || 不参与常量折叠 */
        }
    default:
        return false;
    }
}

/* ---------------- 表达式降级 ---------------- */

static int32_t lower_expr(Lo *lo, AstExpr *e, uint8_t *out_ty);
static void lower_body(Lo *lo, AstStmt **body, uint32_t n, int new_scope);
static int32_t lower_block_value(Lo *lo, AstStmt **body, uint32_t n, uint8_t *ty);

static GtCond inv_cond(GtCond c) {
    switch (c) {
    case GT_CC_E: return GT_CC_NE;
    case GT_CC_NE: return GT_CC_E;
    case GT_CC_L: return GT_CC_GE;
    case GT_CC_GE: return GT_CC_L;
    case GT_CC_LE: return GT_CC_G;
    case GT_CC_G: return GT_CC_LE;
    default: return GT_CC_NE;
    }
}

static int32_t lower_ident_value(Lo *lo, AstExpr *e, uint8_t *ty) {
    Var *v = lookup_var(lo, e->u.ident.name);
    if (v) {
        *ty = v->ty;
        return v->vreg;
    }
    {
        ConstDef c;
        if (find_const(lo, e->u.ident.name, &c)) {
            int32_t r = new_vreg(lo);
            emit_move_imm(lo, r, c.value);
            *ty = c.ty;
            return r;
        }
    }
    lerr(lo, e->line, e->col, "E101", "未定义的变量 `%s`", e->u.ident.name);
    *ty = ATY_UNKNOWN;
    {
        int32_t r = new_vreg(lo);
        emit_move_imm(lo, r, 0);
        return r;
    }
}

/* 比较物化：真/假两路各写 0/1。
 * 布局约定：分支块创建顺序 = 代码布局顺序，fallthrough 落到第一个创建的块。 */
static int32_t lower_compare(Lo *lo, AstBinOp op, int32_t a, int32_t b) {
    GtCond cc;
    uint32_t t_b, e_b, end_b;
    int32_t dst = new_vreg(lo);
    GtOperand cmp_ops[2];
    GtOperand jcc_ops[2];
    switch (op) {
    case AB_EQ: cc = GT_CC_E; break;
    case AB_NE: cc = GT_CC_NE; break;
    case AB_LT: cc = GT_CC_L; break;
    case AB_LE: cc = GT_CC_LE; break;
    case AB_GT: cc = GT_CC_G; break;
    default: cc = GT_CC_GE; break;
    }
    t_b = mkblock(lo);
    e_b = mkblock(lo);
    end_b = mkblock(lo);
    cmp_ops[0] = gt_op_vreg(a, 8);
    cmp_ops[1] = gt_op_vreg(b, 8);
    emit(lo, GT_OP_CMP, cmp_ops, 2);
    jcc_ops[0] = gt_op_imm((int64_t)inv_cond(cc), 8);
    jcc_ops[1] = gt_op_label(e_b);
    emit(lo, GT_OP_JCC, jcc_ops, 2);
    lo->cur_term = 1;
    gb(lo, t_b);
    emit_move_imm(lo, dst, 1);
    emit_jmp(lo, end_b);
    gb(lo, e_b);
    emit_move_imm(lo, dst, 0);
    emit_jmp(lo, end_b);
    gb(lo, end_b);
    return dst;
}

static int32_t lower_logic(Lo *lo, AstBinOp op, int32_t a, AstExpr *rhs, uint8_t *ty) {
    int32_t dst = new_vreg(lo);
    uint32_t short_b = mkblock(lo); /* fallthrough：短路结果 */
    uint32_t eval_b = mkblock(lo);
    PList end_pl;
    uint32_t short_v = (op == AB_LAND) ? 0u : 1u;
    GtOperand jcc[2];
    memset(&end_pl, 0, sizeof(end_pl));
    /* 短路：AND 若 a==0 直接 0；OR 若 a!=0 直接 1 */
    emit_cmp_zero(lo, a);
    jcc[0] = gt_op_imm((int64_t)(op == AB_LAND ? GT_CC_NE : GT_CC_E), 8);
    jcc[1] = gt_op_label(eval_b);
    emit(lo, GT_OP_JCC, jcc, 2);
    lo->cur_term = 1;
    gb(lo, short_b);
    emit_move_imm(lo, dst, short_v);
    emit_jmp_pending(lo, &end_pl);
    gb(lo, eval_b);
    {
        uint8_t rt = ATY_UNKNOWN;
        int32_t r = lower_expr(lo, rhs, &rt);
        if (rt != ATY_BOOL && rt != ATY_UNKNOWN) {
            lerr(lo, rhs->line, rhs->col, "E201", "逻辑运算符要求 bool，实际是 %s", ty_name(rt));
        }
        if (r >= 0) emit_move(lo, dst, r);
    }
    emit_jmp_pending(lo, &end_pl);
    {
        uint32_t end_b = mkblock(lo);
        plist_patch(lo, &end_pl, end_b);
        gb(lo, end_b);
    }
    *ty = ATY_BOOL;
    return dst;
}

static int32_t lower_str_lit(Lo *lo, const char *s) {
    const char *sym = str_intern(s, (uint32_t)strlen(s));
    int32_t r = new_vreg(lo);
    GtOperand ops[2];
    ops[0] = gt_op_vreg(r, 8);
    ops[1] = gt_op_sym(sym, 8);
    emit(lo, GT_OP_ADDR, ops, 2);
    return r;
}

static void call_void1(Lo *lo, const char *sym, int32_t arg) {
    GtOperand ops[3];
    int32_t dst = new_vreg(lo);
    ops[0] = gt_op_vreg(dst, 8);
    ops[1] = gt_op_sym(gt_func_intern(lo->f, sym), 8);
    ops[2] = gt_op_vreg(arg, 8);
    emit(lo, GT_OP_SAFEPOINT, NULL, 0);
    emit(lo, GT_OP_CALL, ops, 3);
}

static void print_bool(Lo *lo, int32_t v) {
    PList end_pl;
    uint32_t t_b, f_b, end_b;
    GtOperand jcc[2];
    memset(&end_pl, 0, sizeof(end_pl));
    t_b = mkblock(lo);
    f_b = mkblock(lo);
    emit_cmp_zero(lo, v);
    jcc[0] = gt_op_imm((int64_t)GT_CC_E, 8);
    jcc[1] = gt_op_label(f_b);
    emit(lo, GT_OP_JCC, jcc, 2);
    lo->cur_term = 1;
    gb(lo, t_b);
    call_void1(lo, "__gt_puts", lower_str_lit(lo, "true"));
    emit_jmp_pending(lo, &end_pl);
    gb(lo, f_b);
    call_void1(lo, "__gt_puts", lower_str_lit(lo, "false"));
    emit_jmp_pending(lo, &end_pl);
    end_b = mkblock(lo);
    plist_patch(lo, &end_pl, end_b);
    gb(lo, end_b);
}

/* put(x) / print(x)：按类型分派到运行时 */
static int32_t lower_print(Lo *lo, AstExpr *e, int newline, uint8_t *ty) {
    uint32_t i;
    if (e->u.call.nargs > 6) {
        lerr(lo, e->line, e->col, "E601", "put/print 最多支持 6 个实参");
    }
    for (i = 0; i < e->u.call.nargs && i < 6; i++) {
        uint8_t at = ATY_UNKNOWN;
        int32_t v = lower_expr(lo, e->u.call.args[i], &at);
        if (at == ATY_STR) call_void1(lo, "__gt_puts", v);
        else if (at == ATY_I64) call_void1(lo, "__gt_puti", v);
        else if (at == ATY_BOOL) print_bool(lo, v);
        else if (at == ATY_VOID) {
        } else if (at == ATY_UNKNOWN) {
        } else {
            lerr(lo, e->u.call.args[i]->line, e->u.call.args[i]->col, "E405", "put/print 暂不支持该类型（%s）",
                 ty_name(at));
        }
    }
    if (newline) call_void1(lo, "__gt_puts", lower_str_lit(lo, "\n"));
    *ty = ATY_VOID;
    {
        int32_t d = new_vreg(lo);
        emit_move_imm(lo, d, 0);
        return d;
    }
}

static int32_t lower_call(Lo *lo, AstExpr *e, uint8_t *ty) {
    FnSig *sig;
    uint32_t i, nargs = e->u.call.nargs;
    int32_t dst;
    GtOperand ops[8];
    if (e->u.call.callee->kind == AX_IDENT) {
        const char *nm = e->u.call.callee->u.ident.name;
        if (strcmp(nm, "put") == 0) return lower_print(lo, e, 1, ty);
        if (strcmp(nm, "print") == 0) return lower_print(lo, e, 0, ty);
    }
    if (e->u.call.callee->kind != AX_IDENT) {
        lerr(lo, e->line, e->col, "E603", "调用目标必须是函数名（成员/表达式调用暂不支持）");
        *ty = ATY_UNKNOWN;
        dst = new_vreg(lo);
        emit_move_imm(lo, dst, 0);
        return dst;
    }
    sig = find_sig(lo, e->u.call.callee->u.ident.name);
    if (!sig) {
        lerr(lo, e->line, e->col, "E102", "未定义的函数 `%s`", e->u.call.callee->u.ident.name);
        *ty = ATY_UNKNOWN;
        dst = new_vreg(lo);
        emit_move_imm(lo, dst, 0);
        return dst;
    }
    if (nargs != sig->nparams) {
        lerr(lo, e->line, e->col, "E601", "函数 `%s` 需要 %u 个参数，实际 %u 个", sig->name,
             (unsigned)sig->nparams, (unsigned)nargs);
    }
    if (nargs > 6) {
        lerr(lo, e->line, e->col, "E601", "当前后端最多支持 6 个实参");
        *ty = ATY_UNKNOWN;
        dst = new_vreg(lo);
        emit_move_imm(lo, dst, 0);
        return dst;
    }
    dst = new_vreg(lo);
    ops[0] = gt_op_vreg(dst, 8);
    ops[1] = gt_op_sym(gt_func_intern(lo->f, sig->name), 8);
    for (i = 0; i < nargs && i < 6; i++) {
        uint8_t at = ATY_UNKNOWN;
        int32_t v = lower_expr(lo, e->u.call.args[i], &at);
        if (i < sig->nparams && at != ATY_UNKNOWN && at != sig->ptypes[i]) {
            lerr(lo, e->u.call.args[i]->line, e->u.call.args[i]->col, "E602", "参数 %u 期望 %s，实际 %s",
                 (unsigned)(i + 1), ty_name(sig->ptypes[i]), ty_name(at));
        }
        if (v < 0) v = new_vreg(lo);
        ops[2 + i] = gt_op_vreg(v, 8);
    }
    emit(lo, GT_OP_SAFEPOINT, NULL, 0);
    emit(lo, GT_OP_CALL, ops, 2 + nargs);
    *ty = sig->ret;
    return dst;
}

static int32_t lower_if_expr(Lo *lo, AstExpr *e, uint8_t *ty) {
    int32_t dst = new_vreg(lo);
    PList end_pl;
    uint32_t i;
    uint8_t val_ty = ATY_UNKNOWN;
    int have_ty = 0;

    memset(&end_pl, 0, sizeof(end_pl));
    /* 先给 dst 一个定义，保证跨块使用时 LIR 校验的顺序无关性 */
    emit_move_imm(lo, dst, 0);

    for (i = 0; i < e->u.ifx.nbranch; i++) {
        AstBranch *br = &e->u.ifx.branches[i];
        uint8_t ct = ATY_UNKNOWN;
        int32_t c = lower_expr(lo, br->cond, &ct);
        PList next_pl;
        uint32_t then_b, next_b;
        memset(&next_pl, 0, sizeof(next_pl));
        if (ct != ATY_BOOL && ct != ATY_UNKNOWN) {
            lerr(lo, br->cond->line, br->cond->col, "E205", "if 条件必须是 bool，实际是 %s", ty_name(ct));
        }
        then_b = mkblock(lo); /* fallthrough */
        emit_jcc_pending(lo, GT_CC_E, c, &next_pl);
        gb(lo, then_b);
        {
            uint8_t bt = ATY_UNKNOWN;
            int32_t v = lower_block_value(lo, br->body, br->nbody, &bt);
            if (v >= 0) emit_move(lo, dst, v);
            else emit_move_imm(lo, dst, 0);
            if (!have_ty && bt != ATY_VOID && bt != ATY_UNKNOWN) {
                val_ty = bt;
                have_ty = 1;
            } else if (have_ty && bt != ATY_VOID && bt != ATY_UNKNOWN && bt != val_ty) {
                lerr(lo, br->cond->line, br->cond->col, "E201", "if 各分支类型不一致");
            }
        }
        emit_jmp_pending(lo, &end_pl);
        next_b = mkblock(lo);
        plist_patch(lo, &next_pl, next_b);
        gb(lo, next_b);
    }
    if (e->u.ifx.has_else) {
        uint8_t bt = ATY_UNKNOWN;
        int32_t v;
        push_scope(lo);
        v = lower_block_value(lo, e->u.ifx.else_body, e->u.ifx.nelse, &bt);
        pop_scope(lo);
        if (v >= 0) emit_move(lo, dst, v);
        else emit_move_imm(lo, dst, 0);
        if (!have_ty && bt != ATY_VOID && bt != ATY_UNKNOWN) {
            val_ty = bt;
            have_ty = 1;
        }
    } else {
        emit_move_imm(lo, dst, 0);
    }
    emit_jmp_pending(lo, &end_pl);
    {
        uint32_t end_b = mkblock(lo);
        plist_patch(lo, &end_pl, end_b);
        gb(lo, end_b);
    }
    *ty = have_ty ? val_ty : ATY_I64;
    return dst;
}

static int32_t lower_binary(Lo *lo, AstExpr *e, uint8_t *ty) {
    AstBinOp op = (AstBinOp)e->u.bin.op;
    uint8_t lt = ATY_UNKNOWN, rt = ATY_UNKNOWN;
    int32_t a = lower_expr(lo, e->u.bin.l, &lt);

    if (op == AB_LAND || op == AB_LOR) {
        if (lt != ATY_BOOL && lt != ATY_UNKNOWN) {
            lerr(lo, e->line, e->col, "E201", "逻辑运算符要求 bool，实际是 %s", ty_name(lt));
        }
        return lower_logic(lo, op, a, e->u.bin.r, ty);
    }

    {
        int32_t b = lower_expr(lo, e->u.bin.r, &rt);
        bool is_cmp = op == AB_EQ || op == AB_NE || op == AB_LT || op == AB_LE || op == AB_GT || op == AB_GE;
        if (lt == ATY_STR || rt == ATY_STR) {
            lerr(lo, e->line, e->col, "E203", "字符串暂不支持算术/比较运算");
            *ty = ATY_UNKNOWN;
            {
                int32_t d = new_vreg(lo);
                emit_move_imm(lo, d, 0);
                return d;
            }
        }
        if (!is_cmp && (lt == ATY_BOOL || rt == ATY_BOOL)) {
            lerr(lo, e->line, e->col, "E203", "算术/位运算不支持 bool（%s）", ty_name(lt == ATY_BOOL ? lt : rt));
        }
        if (is_cmp) {
            if (lt != ATY_UNKNOWN && rt != ATY_UNKNOWN && lt != rt) {
                lerr(lo, e->line, e->col, "E201", "比较两侧类型不一致：%s 与 %s", ty_name(lt), ty_name(rt));
            }
            *ty = ATY_BOOL;
            return lower_compare(lo, op, a, b);
        }
        {
            int32_t dst = new_vreg(lo);
            GtOp lir_op = GT_OP_ADD;
            switch (op) {
            case AB_ADD: lir_op = GT_OP_ADD; break;
            case AB_SUB: lir_op = GT_OP_SUB; break;
            case AB_MUL: lir_op = GT_OP_MUL; break;
            case AB_DIV:
            case AB_IDIV: lir_op = GT_OP_DIV; break;
            case AB_MOD: lir_op = GT_OP_MOD; break;
            case AB_SHL: lir_op = GT_OP_SHL; break;
            case AB_SHR: lir_op = GT_OP_SHR; break;
            case AB_BAND: lir_op = GT_OP_AND; break;
            case AB_BOR: lir_op = GT_OP_OR; break;
            default: lir_op = GT_OP_XOR; break;
            }
            emit_bin(lo, lir_op, dst, a, b);
            *ty = ATY_I64;
            return dst;
        }
    }
}

static int32_t lower_unary(Lo *lo, AstExpr *e, uint8_t *ty) {
    uint8_t st = ATY_UNKNOWN;
    int32_t v = lower_expr(lo, e->u.un.sub, &st);
    int32_t dst = new_vreg(lo);
    GtOperand ops[2];
    if (st == ATY_STR) {
        lerr(lo, e->line, e->col, "E203", "字符串暂不支持一元运算");
        *ty = ATY_UNKNOWN;
        emit_move_imm(lo, dst, 0);
        return dst;
    }
    ops[0] = gt_op_vreg(dst, 8);
    ops[1] = gt_op_vreg(v, 8);
    if (e->u.un.op == AU_NEG) {
        if (st == ATY_BOOL) lerr(lo, e->line, e->col, "E203", "一元 - 不支持 bool");
        emit(lo, GT_OP_NEG, ops, 2);
        *ty = ATY_I64;
    } else if (e->u.un.op == AU_BNOT) {
        if (st == ATY_BOOL) lerr(lo, e->line, e->col, "E203", "按位取反不支持 bool");
        emit(lo, GT_OP_NOT, ops, 2);
        *ty = ATY_I64;
    } else {
        if (st != ATY_BOOL && st != ATY_UNKNOWN) lerr(lo, e->line, e->col, "E201", "! 要求 bool，实际是 %s", ty_name(st));
        emit(lo, GT_OP_NOT, ops, 2); /* bool 以 0/1 表示，按位取反会得到非 0，需规范化 */
        /* 规范化为 0/1：dst = (dst == 0) ? 1 : 0（真 → fallthrough t_b） */
        {
            uint32_t t_b = mkblock(lo), f_b = mkblock(lo), end_b = mkblock(lo);
            GtOperand cmp[2], jcc[2];
            cmp[0] = gt_op_vreg(dst, 8);
            cmp[1] = gt_op_imm(0, 8);
            emit(lo, GT_OP_CMP, cmp, 2);
            jcc[0] = gt_op_imm((int64_t)GT_CC_NE, 8);
            jcc[1] = gt_op_label(f_b);
            emit(lo, GT_OP_JCC, jcc, 2);
            lo->cur_term = 1;
            gb(lo, t_b);
            emit_move_imm(lo, dst, 1);
            emit_jmp(lo, end_b);
            gb(lo, f_b);
            emit_move_imm(lo, dst, 0);
            emit_jmp(lo, end_b);
            gb(lo, end_b);
        }
        *ty = ATY_BOOL;
    }
    return dst;
}

static int32_t lower_expr(Lo *lo, AstExpr *e, uint8_t *out_ty) {
    if (!e) {
        *out_ty = ATY_UNKNOWN;
        return -1;
    }
    switch ((AstExprKind)e->kind) {
    case AX_INT: {
        int32_t r = new_vreg(lo);
        emit_move_imm(lo, r, e->u.ival);
        *out_ty = ATY_I64;
        return r;
    }
    case AX_BOOL: {
        int32_t r = new_vreg(lo);
        emit_move_imm(lo, r, e->u.ival ? 1 : 0);
        *out_ty = ATY_BOOL;
        return r;
    }
    case AX_IDENT:
        return lower_ident_value(lo, e, out_ty);
    case AX_STR: {
        const char *sym = str_intern(e->u.str, (uint32_t)strlen(e->u.str));
        int32_t r = new_vreg(lo);
        GtOperand ops[2];
        ops[0] = gt_op_vreg(r, 8);
        ops[1] = gt_op_sym(sym, 8);
        emit(lo, GT_OP_ADDR, ops, 2);
        *out_ty = ATY_STR;
        return r;
    }
    case AX_UNARY:
        return lower_unary(lo, e, out_ty);
    case AX_BINARY:
        return lower_binary(lo, e, out_ty);
    case AX_CALL:
        return lower_call(lo, e, out_ty);
    case AX_IF:
        return lower_if_expr(lo, e, out_ty);
    default:
        *out_ty = ATY_UNKNOWN;
        {
            int32_t r = new_vreg(lo);
            emit_move_imm(lo, r, 0);
            return r;
        }
    }
}

/* ---------------- 语句降级 ---------------- */

static void lower_stmt(Lo *lo, AstStmt *s);

static int32_t lower_block_value(Lo *lo, AstStmt **body, uint32_t n, uint8_t *ty) {
    uint32_t i;
    int32_t v = -1;
    *ty = ATY_VOID;
    for (i = 0; i < n; i++) {
        if (lo->cur_term && i + 1 < n) break;
        if (i + 1 == n && body[i]->kind == AS_EXPR) {
            if (lo->cur_term) break;
            v = lower_expr(lo, body[i]->u.expr, ty);
            return v;
        }
        lower_stmt(lo, body[i]);
    }
    return v;
}

static void lower_body(Lo *lo, AstStmt **body, uint32_t n, int new_scope) {
    uint32_t i;
    if (new_scope) push_scope(lo);
    for (i = 0; i < n; i++) {
        if (lo->cur_term) break; /* 终结后的语句是死代码 */
        lower_stmt(lo, body[i]);
    }
    if (new_scope) pop_scope(lo);
}

static void lower_if_stmt(Lo *lo, AstStmt *s) {
    uint8_t ct = ATY_UNKNOWN;
    int32_t c = lower_expr(lo, s->u.ifs.cond, &ct);
    PList else_pl, end_pl;
    uint32_t then_b, else_b, end_b;
    memset(&else_pl, 0, sizeof(else_pl));
    memset(&end_pl, 0, sizeof(end_pl));
    if (ct != ATY_BOOL && ct != ATY_UNKNOWN) {
        lerr(lo, s->u.ifs.cond->line, s->u.ifs.cond->col, "E205", "if 条件必须是 bool，实际是 %s", ty_name(ct));
    }
    then_b = mkblock(lo); /* fallthrough */
    emit_jcc_pending(lo, GT_CC_E, c, &else_pl);
    gb(lo, then_b);
    lower_body(lo, s->u.ifs.body, s->u.ifs.nbody, 1);
    if (!lo->cur_term) emit_jmp_pending(lo, &end_pl);
    else_b = mkblock(lo);
    plist_patch(lo, &else_pl, else_b);
    gb(lo, else_b);
    lower_body(lo, s->u.ifs.else_body, s->u.ifs.nelse, 1);
    if (!lo->cur_term) emit_jmp_pending(lo, &end_pl);
    end_b = mkblock(lo);
    plist_patch(lo, &end_pl, end_b);
    gb(lo, end_b);
}

static void lower_while(Lo *lo, AstStmt *s) {
    uint32_t cond_b, body_b, end_b;
    int32_t c;
    uint8_t ct = ATY_UNKNOWN;
    int level;
    cond_b = mkblock(lo);
    emit_jmp(lo, cond_b);
    gb(lo, cond_b);
    c = lower_expr(lo, s->u.whiles.cond, &ct);
    if (ct != ATY_BOOL && ct != ATY_UNKNOWN) {
        lerr(lo, s->u.whiles.cond->line, s->u.whiles.cond->col, "E205", "while 条件必须是 bool，实际是 %s",
             ty_name(ct));
    }
    level = lo->nloops;
    memset(&lo->pl_brk[level], 0, sizeof(PList));
    memset(&lo->pl_cont[level], 0, sizeof(PList));
    body_b = mkblock(lo);
    emit_jcc_pending(lo, GT_CC_E, c, &lo->pl_brk[level]); /* 假 → 结束 */
    gb(lo, body_b);
    lo->nloops = level + 1;
    lower_body(lo, s->u.whiles.body, s->u.whiles.nbody, 1);
    lo->nloops = level;
    if (!lo->cur_term) emit_jmp(lo, cond_b);
    end_b = mkblock(lo);
    plist_patch(lo, &lo->pl_brk[level], end_b);
    gb(lo, end_b);
}

static void emit_cmp_jcc_pending(Lo *lo, int32_t a, int32_t b, GtCond cc, PList *pl) {
    GtOperand cmp[2], jcc[2];
    uint32_t idx;
    cmp[0] = gt_op_vreg(a, 8);
    cmp[1] = gt_op_vreg(b, 8);
    emit(lo, GT_OP_CMP, cmp, 2);
    jcc[0] = gt_op_imm((int64_t)cc, 8);
    jcc[1] = gt_op_label(0);
    idx = emit_raw(lo, GT_OP_JCC, jcc, 2);
    plist_add(pl, idx, 1);
    lo->cur_term = 1;
}

static void lower_loop(Lo *lo, AstStmt *s) {
    uint32_t cond_b, body_b, step_b, end_b;
    int32_t count_v = -1, i_v;
    int level;

    if (s->u.loops.count) {
        uint8_t ct = ATY_UNKNOWN;
        count_v = lower_expr(lo, s->u.loops.count, &ct);
        if (ct == ATY_BOOL) lerr(lo, s->u.loops.count->line, s->u.loops.count->col, "E203", "loop 次数必须是整数");
    }
    i_v = new_vreg(lo);
    emit_move_imm(lo, i_v, 0);
    cond_b = mkblock(lo);
    body_b = mkblock(lo);
    emit_jmp(lo, cond_b);
    gb(lo, cond_b);
    level = lo->nloops;
    memset(&lo->pl_brk[level], 0, sizeof(PList));
    memset(&lo->pl_cont[level], 0, sizeof(PList));
    if (count_v >= 0) {
        emit_cmp_jcc_pending(lo, i_v, count_v, GT_CC_GE, &lo->pl_brk[level]); /* i >= count → end */
    } else {
        emit_jmp(lo, body_b);
    }
    gb(lo, body_b);
    lo->nloops = level + 1;
    lower_body(lo, s->u.loops.body, s->u.loops.nbody, 1);
    lo->nloops = level;
    if (!lo->cur_term) emit_jmp_pending(lo, &lo->pl_cont[level]);
    step_b = mkblock(lo);
    end_b = mkblock(lo);
    plist_patch(lo, &lo->pl_cont[level], step_b);
    plist_patch(lo, &lo->pl_brk[level], end_b);
    gb(lo, step_b);
    {
        int32_t one = new_vreg(lo);
        emit_move_imm(lo, one, 1);
        emit_bin(lo, GT_OP_ADD, i_v, i_v, one);
        emit_jmp(lo, cond_b);
    }
    gb(lo, end_b);
}

static void lower_for(Lo *lo, AstStmt *s) {
    uint8_t lt = ATY_UNKNOWN, ht = ATY_UNKNOWN;
    int32_t lo_v = lower_expr(lo, s->u.fors.lo, &lt);
    int32_t hi_v = lower_expr(lo, s->u.fors.hi, &ht);
    int32_t i_v = new_vreg(lo);
    uint32_t cond_b, body_b, step_b, end_b;
    int level;
    (void)lt;
    (void)ht;
    push_scope(lo);
    emit_move(lo, i_v, lo_v);
    declare_var(lo, s->u.fors.var, i_v, ATY_I64, 1);
    cond_b = mkblock(lo);
    body_b = mkblock(lo);
    emit_jmp(lo, cond_b);
    gb(lo, cond_b);
    level = lo->nloops;
    memset(&lo->pl_brk[level], 0, sizeof(PList));
    memset(&lo->pl_cont[level], 0, sizeof(PList));
    emit_cmp_jcc_pending(lo, i_v, hi_v, GT_CC_GE, &lo->pl_brk[level]); /* i >= hi → end */
    gb(lo, body_b);
    lo->nloops = level + 1;
    {
        uint32_t k;
        for (k = 0; k < s->u.fors.nbody; k++) {
            if (lo->cur_term) break;
            lower_stmt(lo, s->u.fors.body[k]);
        }
    }
    lo->nloops = level;
    if (!lo->cur_term) emit_jmp_pending(lo, &lo->pl_cont[level]);
    step_b = mkblock(lo);
    end_b = mkblock(lo);
    plist_patch(lo, &lo->pl_cont[level], step_b);
    plist_patch(lo, &lo->pl_brk[level], end_b);
    gb(lo, step_b);
    {
        int32_t one = new_vreg(lo);
        emit_move_imm(lo, one, 1);
        emit_bin(lo, GT_OP_ADD, i_v, i_v, one);
        emit_jmp(lo, cond_b);
    }
    gb(lo, end_b);
    pop_scope(lo);
}

static void lower_assign(Lo *lo, AstStmt *s) {
    Var *v = lookup_var(lo, s->u.assign.name);
    uint8_t vt = ATY_UNKNOWN;
    int32_t val;
    if (s->u.assign.inc != 0) {
        if (!v) {
            lerr(lo, s->line, s->col, "E101", "未定义的变量 `%s`", s->u.assign.name);
            return;
        }
        if (!v->mut) {
            lerr(lo, s->line, s->col, "E204", "不可变变量 `%s` 不能自增/自减", s->u.assign.name);
            return;
        }
        {
            int32_t one = new_vreg(lo);
            int32_t t = new_vreg(lo);
            emit_move_imm(lo, one, 1);
            emit_bin(lo, s->u.assign.inc == 1 ? GT_OP_ADD : GT_OP_SUB, t, v->vreg, one);
            emit_move(lo, v->vreg, t);
        }
        return;
    }
    val = lower_expr(lo, s->u.assign.value, &vt);
    if (!v) {
        /* 裸赋值：未定义时自动声明（文档 5.1） */
        int32_t nv = new_vreg(lo);
        emit_move(lo, nv, val);
        declare_var(lo, s->u.assign.name, nv, vt == ATY_UNKNOWN ? ATY_I64 : vt, 1);
        return;
    }
    if (!v->mut) {
        lerr(lo, s->line, s->col, "E204", "不可变变量 `%s` 不能赋值", s->u.assign.name);
        return;
    }
    if (s->u.assign.op == GT_TK_ASSIGN) {
        if (v->ty != ATY_UNKNOWN && vt != ATY_UNKNOWN && v->ty != vt) {
            lerr(lo, s->line, s->col, "E202", "赋值类型不兼容：%s ← %s", ty_name(v->ty), ty_name(vt));
        }
        emit_move(lo, v->vreg, val);
    } else {
        GtOp op = GT_OP_ADD;
        int32_t t;
        switch ((GtTok)s->u.assign.op) {
        case GT_TK_PLUSEQ: op = GT_OP_ADD; break;
        case GT_TK_MINUSEQ: op = GT_OP_SUB; break;
        case GT_TK_STAREQ: op = GT_OP_MUL; break;
        case GT_TK_SLASHEQ: op = GT_OP_DIV; break;
        case GT_TK_PERCENTEQ: op = GT_OP_MOD; break;
        case GT_TK_AMPEQ: op = GT_OP_AND; break;
        case GT_TK_PIPEEQ: op = GT_OP_OR; break;
        case GT_TK_CARETEQ: op = GT_OP_XOR; break;
        case GT_TK_SHLEQ: op = GT_OP_SHL; break;
        default: op = GT_OP_SHR; break;
        }
        t = new_vreg(lo);
        emit_bin(lo, op, t, v->vreg, val);
        emit_move(lo, v->vreg, t);
    }
}

static void lower_let(Lo *lo, AstStmt *s) {
    uint8_t init_ty = ATY_UNKNOWN;
    uint8_t decl = s->u.let.has_ty ? s->u.let.ty : ATY_UNKNOWN;
    int32_t v = lower_expr(lo, s->u.let.init, &init_ty);
    int32_t nv = new_vreg(lo);
    uint8_t ty = decl != ATY_UNKNOWN ? decl : (init_ty != ATY_UNKNOWN ? init_ty : ATY_I64);
    if (decl != ATY_UNKNOWN && init_ty != ATY_UNKNOWN && decl != init_ty) {
        lerr(lo, s->line, s->col, "E202", "变量 `%s` 声明为 %s，初始值是 %s", s->u.let.name, ty_name(decl),
             ty_name(init_ty));
    }
    if (decl == ATY_VOID || init_ty == ATY_VOID) {
        lerr(lo, s->line, s->col, "E201", "变量 `%s` 不能是 void", s->u.let.name);
    }
    emit_move(lo, nv, v);
    declare_var(lo, s->u.let.name, nv, ty, s->u.let.is_const ? 0 : (s->u.let.mut ? 1 : 0));
}

static void lower_stmt(Lo *lo, AstStmt *s) {
    if (!s || lo->cur_term) return;
    switch ((AstStmtKind)s->kind) {
    case AS_LET:
    case AS_CONST:
        lower_let(lo, s);
        break;
    case AS_ASSIGN:
        lower_assign(lo, s);
        break;
    case AS_IF:
        lower_if_stmt(lo, s);
        break;
    case AS_WHILE:
        lower_while(lo, s);
        break;
    case AS_LOOP:
        lower_loop(lo, s);
        break;
    case AS_FOR:
        lower_for(lo, s);
        break;
    case AS_BREAK:
        if (lo->nloops == 0) {
            lerr(lo, s->line, s->col, "E303", "break 出现在循环外");
            break;
        }
        emit_jmp_pending(lo, &lo->pl_brk[lo->nloops - 1]);
        break;
    case AS_CONTINUE:
        if (lo->nloops == 0) {
            lerr(lo, s->line, s->col, "E303", "continue 出现在循环外");
            break;
        }
        emit_jmp_pending(lo, &lo->pl_cont[lo->nloops - 1]);
        break;
    case AS_RETURN: {
        uint8_t vt = ATY_UNKNOWN;
        int32_t v = -1;
        if (s->u.ret.has) {
            v = lower_expr(lo, s->u.ret.value, &vt);
            if (lo->has_ret_ann && lo->ret_ty != ATY_VOID && lo->ret_ty != ATY_UNKNOWN && vt != ATY_UNKNOWN &&
                vt != lo->ret_ty) {
                lerr(lo, s->line, s->col, "E201", "返回值类型应为 %s，实际是 %s", ty_name(lo->ret_ty), ty_name(vt));
            }
        }
        emit_ret(lo, v);
        break;
    }
    case AS_BLOCK:
        lower_body(lo, s->u.block.body, s->u.block.nbody, 0);
        break;
    case AS_EXPR: {
        uint8_t t = ATY_UNKNOWN;
        lower_expr(lo, s->u.expr, &t);
        break;
    }
    default:
        break;
    }
}

/* ---------------- 函数与程序 ---------------- */

static GtFunc *lower_func(Lo *global, AstFunc *af, uint32_t idx) {
    Lo lo;
    uint32_t i;
    GtFunc *f;

    lo = *global; /* 拷贝全局表 */
    f = gt_func_new(af->name, 64);
    lo.f = f;
    lo.scopes = NULL;
    lo.nscope = lo.scap = 0;
    lo.next_vreg = 0;
    lo.errors = 0;
    lo.cur_block = gt_block_new(f);
    lo.cur_term = 0;
    lo.nloops = 0;
    lo.ret_ty = af->has_ret ? af->ret_ty : ATY_I64;
    lo.has_ret_ann = af->has_ret;
    lo.in_func = 1;

    push_scope(&lo);
    for (i = 0; i < af->nparams; i++) {
        uint8_t pt = af->params[i].has_ty ? af->params[i].ty : ATY_I64;
        int32_t v = new_vreg(&lo);
        GtOperand ops[2];
        ops[0] = gt_op_vreg(v, 8);
        ops[1] = gt_op_imm((int64_t)i, 8);
        emit(&lo, GT_OP_ARG, ops, 2);
        if (pt == ATY_VOID) {
            lerr(&lo, af->params[i].line, 1, "E201", "参数 `%s` 不能是 void", af->params[i].name);
            pt = ATY_I64;
        }
        declare_var(&lo, af->params[i].name, v, pt, 1);
    }
    lower_body(&lo, af->body, af->nbody, 0);
    if (!lo.cur_term) emit_ret(&lo, -1);
    pop_scope(&lo);

    f->nparams = af->nparams;
    f->vreg_count = (uint32_t)lo.next_vreg;
    f->frame_size = 16;
    global->errors += lo.errors;
    while (lo.nscope > 0) pop_scope(&lo);
    free(lo.scopes);
    (void)idx;
    return f;
}

static void collect_sigs(Lo *g, const AstProgram *prog) {
    uint32_t i, k;
    for (i = 0; i < prog->nfuncs; i++) {
        const AstFunc *af = prog->funcs[i];
        FnSig sig;
        uint32_t dup;
        memset(&sig, 0, sizeof(sig));
        sig.name = gt_xstrdup(af->name);
        sig.ret = af->has_ret ? af->ret_ty : ATY_I64;
        sig.nparams = af->nparams;
        sig.ptypes = (uint8_t *)gt_xcalloc(af->nparams ? af->nparams : 1, 1);
        for (k = 0; k < af->nparams; k++) sig.ptypes[k] = af->params[k].has_ty ? af->params[k].ty : ATY_I64;
        for (dup = 0; dup < g->nsig; dup++) {
            if (strcmp(g->sigs[dup].name, sig.name) == 0) {
                gt_diag(GT_DIAG_ERROR, "%s:%u:1: E000: 重复定义的函数 `%s`", g->srcname, (unsigned)af->line,
                        af->name);
                g->errors++;
            }
        }
        g->sigs = (FnSig *)gt_xrealloc(g->sigs, sizeof(FnSig) * (g->nsig + 1));
        g->sigs[g->nsig++] = sig;
    }
}

static void collect_consts(Lo *g, const AstProgram *prog) {
    uint32_t i;
    for (i = 0; i < prog->nconsts; i++) {
        const AstConst *ac = prog->consts[i];
        int64_t v = 0;
        uint8_t ty = ATY_UNKNOWN;
        if (!eval_const(g, ac->init, &v, &ty)) {
            gt_diag(GT_DIAG_ERROR, "%s:%u:1: E206: 常量 `%s` 的初始值不是常量表达式", g->srcname, (unsigned)ac->line,
                    ac->name);
            g->errors++;
            continue;
        }
        if (ac->has_ty && ac->ty != ty && ac->ty != ATY_UNKNOWN) {
            gt_diag(GT_DIAG_ERROR, "%s:%u:1: E202: 常量 `%s` 声明为 %s，实际是 %s", g->srcname, (unsigned)ac->line,
                    ac->name, ty_name(ac->ty), ty_name(ty));
            g->errors++;
            continue;
        }
        g->consts = (ConstDef *)gt_xrealloc(g->consts, sizeof(ConstDef) * (g->nconst + 1));
        g->consts[g->nconst].name = gt_xstrdup(ac->name);
        g->consts[g->nconst].value = v;
        g->consts[g->nconst].ty = ac->has_ty ? ac->ty : ty;
        g->nconst++;
    }
}

static void free_lo(Lo *g) {
    uint32_t i;
    for (i = 0; i < g->nsig; i++) {
        free(g->sigs[i].name);
        free(g->sigs[i].ptypes);
    }
    free(g->sigs);
    for (i = 0; i < g->nconst; i++) free(g->consts[i].name);
    free(g->consts);
    while (g->nscope > 0) pop_scope(g);
    free(g->scopes);
}

GtFunc **gt_front_lower_source(const char *name, const char *src, uint32_t *out_n, int *errors) {
    GtTokens toks;
    AstProgram *prog;
    Lo g;
    GtFunc **funcs = NULL;
    uint32_t i, nfuncs = 0;
    int lex_errors = 0, parse_errors = 0;

    if (errors) *errors = 0;
    if (out_n) *out_n = 0;
    reset_strs();
    memset(&toks, 0, sizeof(toks));
    if (!gt_lex_all(name, src, &toks, &lex_errors)) {
        if (errors) *errors = lex_errors;
        gt_tokens_free(&toks);
        return NULL;
    }
    prog = gt_parse_program(name, &toks, &parse_errors);
    gt_tokens_free(&toks);
    if (!prog) {
        if (errors) *errors = parse_errors ? parse_errors : 1;
        return NULL;
    }
    nfuncs = prog->nfuncs;

    memset(&g, 0, sizeof(g));
    g.srcname = name ? name : "<source>";
    collect_sigs(&g, prog);
    collect_consts(&g, prog);
    if (g.errors == 0) {
        for (i = 0; i < nfuncs; i++) {
            GtFunc *f = lower_func(&g, prog->funcs[i], i);
            funcs = (GtFunc **)gt_xrealloc(funcs, sizeof(GtFunc *) * (i + 1));
            funcs[i] = f;
        }
    }
    gt_ast_program_free(prog);
    if (g.errors != 0) {
        for (i = 0; funcs && i < nfuncs; i++) gt_func_free(funcs[i]);
        free(funcs);
        funcs = NULL;
    }
    if (errors) *errors = g.errors;
    if (out_n) *out_n = funcs ? nfuncs : 0;
    free_lo(&g);
    return funcs;
}

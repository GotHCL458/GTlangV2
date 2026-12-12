#include "gt_front.h"

#include "gt_ast.h"
#include "gt_diag.h"
#include "gt_ir.h"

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

typedef struct StructDef {
    char *name;
    uint32_t nfields;
    char **fnames;
    uint8_t *ftypes;
} StructDef;

typedef struct VariantDef {
    char *name;
    uint32_t nparams;
    uint8_t *ptypes;
    uint32_t pslots; /* 载荷占用的连续槽数 */
} VariantDef;

typedef struct EnumDef {
    char *name;
    uint32_t nvariants;
    VariantDef *variants;
    uint32_t max_payload;
} EnumDef;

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
    const char *loop_label[32];
    int nloops;
    FnSig *sigs;
    uint32_t nsig;
    ConstDef *consts;
    uint32_t nconst;
    StructDef *structs;
    uint32_t nstructs;
    EnumDef *enums;
    uint32_t nenums;
    uint8_t ret_ty;
    uint8_t has_ret_ann;
    int in_func;
    AstExpr **defers; /* defer 语句（LIFO 于返回前执行） */
    uint32_t ndefers, capdefers;
    struct {
        int32_t thrown;
        PList throws; /* throw 跳转点，handler 块创建后补齐 */
    } trys[32];
    int ntrys;
    struct {
        AstStmt **body;
        uint32_t n;
    } filys[32];
    int nfilys;
} Lo;

static int64_t f64_to_bits(double d);

/* ---------------- 元组/容器类型表 ----------------
 * 单字节类型空间里 160..255 段是参数化类型表：表项记录 kind 与元素类型序列。
 * kind: 0=元组（多槽值）1=list 2=set 3=map（后三者是单槽句柄）。 */
typedef struct TupleDef {
    uint8_t *etys;
    uint32_t n;
    uint8_t kind;
} TupleDef;

static TupleDef *g_tup;
static uint32_t g_ntup, g_captup;

static void reset_tuples(void) {
    uint32_t i;
    for (i = 0; i < g_ntup; i++) free(g_tup[i].etys);
    free(g_tup);
    g_tup = NULL;
    g_ntup = g_captup = 0;
}

static TupleDef *tuple_def_of_ty(uint8_t ty) {
    uint32_t id;
    if (!ATY_IS_TUPLE(ty)) return NULL;
    id = (uint32_t)(ty - ATY_TUPLE_BASE);
    if (id >= g_ntup) return NULL;
    return &g_tup[id];
}

static bool is_tuple_ty(uint8_t t) {
    TupleDef *td = tuple_def_of_ty(t);
    return td && td->kind == 0;
}

static bool is_list_ty(uint8_t t) {
    TupleDef *td = tuple_def_of_ty(t);
    return td && td->kind == 1;
}

static bool is_set_ty(uint8_t t) {
    TupleDef *td = tuple_def_of_ty(t);
    return td && td->kind == 2;
}

static bool is_map_ty(uint8_t t) {
    TupleDef *td = tuple_def_of_ty(t);
    return td && td->kind == 3;
}

/* 多槽聚合值（结构体/枚举/元组）：需要逐槽复制、按指针返回 */
static bool is_multi_ty(uint8_t t) {
    return ATY_IS_STRUCT(t) || ATY_IS_ENUM(t) || is_tuple_ty(t);
}

static uint8_t cont_elem_ty(uint8_t t) {
    TupleDef *td = tuple_def_of_ty(t);
    if (td && (td->kind == 1 || td->kind == 2) && td->n >= 1) return td->etys[0];
    return ATY_UNKNOWN;
}

static uint8_t map_key_ty(uint8_t t) {
    TupleDef *td = tuple_def_of_ty(t);
    if (td && td->kind == 3 && td->n >= 1) return td->etys[0];
    return ATY_UNKNOWN;
}

static uint8_t map_val_ty(uint8_t t) {
    TupleDef *td = tuple_def_of_ty(t);
    if (td && td->kind == 3 && td->n >= 2) return td->etys[1];
    return ATY_UNKNOWN;
}

/* kind 4 = 闭包类型：etys[0]=参数个数，etys[1]=返回类型（可未知） */
static uint8_t ensure_agg_ty(uint8_t kind, const uint8_t *etys, uint32_t n);

static bool is_closure_ty(uint8_t t) {
    TupleDef *td = tuple_def_of_ty(t);
    return td && td->kind == 4;
}

static uint8_t closure_nparams(uint8_t t) {
    TupleDef *td = tuple_def_of_ty(t);
    return td && td->kind == 4 && td->n >= 1 ? td->etys[0] : 0;
}

static uint8_t closure_ret_ty(uint8_t t) {
    TupleDef *td = tuple_def_of_ty(t);
    return td && td->kind == 4 && td->n >= 2 ? td->etys[1] : ATY_UNKNOWN;
}

static bool closure_compat(uint8_t a, uint8_t b) { return is_closure_ty(a) && is_closure_ty(b); }

/* ---------------- trait / impl 表（dyn 动态分发） ---------------- */
typedef struct TraitDef {
    char *name;
    char **methods;
    uint32_t nmethods;
} TraitDef;

typedef struct ImplDef {
    int trait;      /* g_traits 下标，-1 表示固有 impl */
    int struct_idx; /* lo->structs 下标 */
} ImplDef;

static TraitDef *g_traits;
static uint32_t g_ntraits;
static ImplDef *g_impls;
static uint32_t g_nimpls;

static void reset_traits(void) {
    uint32_t i, k;
    for (i = 0; i < g_ntraits; i++) {
        free(g_traits[i].name);
        for (k = 0; k < g_traits[i].nmethods; k++) free(g_traits[i].methods[k]);
        free(g_traits[i].methods);
    }
    free(g_traits);
    g_traits = NULL;
    g_ntraits = 0;
    free(g_impls);
    g_impls = NULL;
    g_nimpls = 0;
}

static int find_trait_idx(const char *name) {
    uint32_t i;
    if (!name) return -1;
    for (i = 0; i < g_ntraits; i++) {
        if (strcmp(g_traits[i].name, name) == 0) return (int)i;
    }
    return -1;
}

/* kind 5 = dyn trait 对象：两个槽 [对象块指针, impl 下标] */
static bool is_dyn_ty(uint8_t t) {
    TupleDef *td = tuple_def_of_ty(t);
    return td && td->kind == 5;
}

static int dyn_trait_idx(uint8_t t) {
    TupleDef *td = tuple_def_of_ty(t);
    return td && td->kind == 5 && td->n >= 1 ? (int)td->etys[0] : -1;
}

static uint8_t make_dyn_ty(int trait_idx) {
    uint8_t et = (uint8_t)trait_idx;
    return ensure_agg_ty(5, &et, 1);
}

static uint8_t make_closure_ty(uint32_t nparams, uint8_t ret) {
    uint8_t et[2];
    et[0] = (uint8_t)nparams;
    et[1] = ret;
    return ensure_agg_ty(4, et, 2);
}

static int ensure_option_ty(Lo *g, uint8_t pt);

/* 待降级的闭包函数（创建点入队，主函数之后统一降级） */
static AstFunc **g_closures;
static uint32_t g_nclos, g_capclos;

static void reset_closures(void) {
    free(g_closures);
    g_closures = NULL;
    g_nclos = g_capclos = 0;
}

static void queue_closure(AstFunc *f) {
    if (g_nclos == g_capclos) {
        g_capclos = g_capclos ? g_capclos * 2 : 4;
        g_closures = (AstFunc **)gt_xrealloc(g_closures, sizeof(AstFunc *) * g_capclos);
    }
    g_closures[g_nclos++] = f;
}

static void ty_name_into(Lo *lo, uint8_t t, char *buf, size_t cap);

/* 名称环形缓冲：同一格式串里多次调用 ty_name 也不会互相覆盖 */
static const char *ty_name(Lo *lo, uint8_t t) {
    static char ring[8][256];
    static int slot;
    char *buf = ring[slot++ & 7];
    ty_name_into(lo, t, buf, 256);
    return buf;
}

static void ty_name_into(Lo *lo, uint8_t t, char *buf, size_t cap) {
    if (ATY_IS_STRUCT(t)) {
        uint32_t id = (uint32_t)(t - ATY_STRUCT_BASE);
        if (lo && id < lo->nstructs) snprintf(buf, cap, "%s", lo->structs[id].name);
        else snprintf(buf, cap, "%s", "<结构体>");
        return;
    }
    if (ATY_IS_ENUM(t)) {
        uint32_t id = (uint32_t)(t - ATY_ENUM_BASE);
        if (lo && id < lo->nenums) snprintf(buf, cap, "%s", lo->enums[id].name);
        else snprintf(buf, cap, "%s", "<枚举>");
        return;
    }
    if (ATY_IS_TUPLE(t)) {
        TupleDef *td = tuple_def_of_ty(t);
        size_t len = 0;
        uint32_t i;
        char open = '(';
        char close = ')';
        if (!td) {
            snprintf(buf, cap, "%s", "<聚合>");
            return;
        }
        if (td->kind == 4) {
            snprintf(buf, cap, "fn");
            return;
        }
        if (td->kind == 5) {
            int ti = td->n >= 1 ? (int)td->etys[0] : -1;
            if (ti >= 0 && (uint32_t)ti < g_ntraits) snprintf(buf, cap, "dyn %s", g_traits[ti].name);
            else snprintf(buf, cap, "dyn ?");
            return;
        }
        if (td->kind == 1) {
            snprintf(buf, cap, "list[");
            len = strlen(buf);
            open = 0;
            close = ']';
        } else if (td->kind == 2) {
            snprintf(buf, cap, "set[");
            len = strlen(buf);
            open = 0;
            close = ']';
        } else if (td->kind == 3) {
            snprintf(buf, cap, "map[");
            len = strlen(buf);
            open = 0;
            close = ']';
        } else if (len + 1 < cap) {
            buf[len++] = open;
        }
        for (i = 0; i < td->n; i++) {
            char tmp[96];
            size_t tl;
            ty_name_into(lo, td->etys[i], tmp, sizeof(tmp));
            tl = strlen(tmp);
            if (i && len + 1 < cap) buf[len++] = ',';
            if (len + tl < cap) {
                memcpy(buf + len, tmp, tl);
                len += tl;
            }
        }
        if (len + 1 < cap) buf[len++] = close;
        buf[len] = '\0';
        return;
    }
    switch ((AstType)t) {
    case ATY_I64: snprintf(buf, cap, "%s", "i64"); return;
    case ATY_BOOL: snprintf(buf, cap, "%s", "bool"); return;
    case ATY_STR: snprintf(buf, cap, "%s", "str"); return;
    case ATY_F64: snprintf(buf, cap, "%s", "f64"); return;
    case ATY_F32: snprintf(buf, cap, "%s", "f32"); return;
    case ATY_DEC: snprintf(buf, cap, "%s", "decimal"); return;
    case ATY_VOID: snprintf(buf, cap, "%s", "void"); return;
    case ATY_UNKNOWN: snprintf(buf, cap, "%s", "未知"); return;
    default: snprintf(buf, cap, "%s", "不支持的类型"); return;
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
static int g_used_floats;
static bool g_bare_target;

bool gt_front_used_floats(void) { return g_used_floats != 0; }

void gt_front_set_bare(bool on) { g_bare_target = on; }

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

/* ---------------- 结构体表 ---------------- */

static int find_struct_idx(Lo *lo, const char *name) {
    uint32_t i;
    for (i = 0; i < lo->nstructs; i++) {
        if (strcmp(lo->structs[i].name, name) == 0) return (int)i;
    }
    return -1;
}

static StructDef *struct_def_of_ty(Lo *lo, uint8_t ty) {
    uint32_t id;
    if (!ATY_IS_STRUCT(ty)) return NULL;
    id = (uint32_t)(ty - ATY_STRUCT_BASE);
    if (!lo || id >= lo->nstructs) return NULL;
    return &lo->structs[id];
}

static int field_index(const StructDef *sd, const char *name) {
    uint32_t i;
    if (!sd) return -1;
    for (i = 0; i < sd->nfields; i++) {
        if (strcmp(sd->fnames[i], name) == 0) return (int)i;
    }
    return -1;
}

static int find_enum_idx(Lo *lo, const char *name) {
    uint32_t i;
    for (i = 0; i < lo->nenums; i++) {
        if (strcmp(lo->enums[i].name, name) == 0) return (int)i;
    }
    return -1;
}

static EnumDef *enum_def_of_ty(Lo *lo, uint8_t ty) {
    uint32_t id;
    if (!ATY_IS_ENUM(ty)) return NULL;
    id = (uint32_t)(ty - ATY_ENUM_BASE);
    if (!lo || id >= lo->nenums) return NULL;
    return &lo->enums[id];
}

/* Option/Result 单态化后同一族的不同枚举互相兼容（None 可为任意 Option[T]） */
static bool enum_family_compat(Lo *lo, uint8_t a, uint8_t b) {
    EnumDef *ea = enum_def_of_ty(lo, a);
    EnumDef *eb = enum_def_of_ty(lo, b);
    size_t la, lb;
    if (!ea || !eb) return false;
    if (strcmp(ea->name, eb->name) == 0) return true;
    la = strcspn(ea->name, "[");
    lb = strcspn(eb->name, "[");
    if (la != lb || memcmp(ea->name, eb->name, la) != 0) return false;
    return (la == 6 && (memcmp(ea->name, "Option", 6) == 0 || memcmp(ea->name, "Result", 6) == 0));
}

static int enum_variant_index(const EnumDef *ed, const char *name) {
    uint32_t i;
    if (!ed) return -1;
    for (i = 0; i < ed->nvariants; i++) {
        if (strcmp(ed->variants[i].name, name) == 0) return (int)i;
    }
    return -1;
}

/* 类型占用的连续 vreg 槽数：标量 1、结构体字段数、枚举 1+最大载荷数、元组为元素槽数之和 */
static uint32_t ty_slots(Lo *lo, uint8_t ty) {
    StructDef *sd = struct_def_of_ty(lo, ty);
    EnumDef *ed = enum_def_of_ty(lo, ty);
    TupleDef *td = tuple_def_of_ty(ty);
    if (sd) return sd->nfields ? sd->nfields : 1;
    if (ed) return 1 + ed->max_payload;
    if (td) {
        uint32_t i, n = 0;
        if (td->kind != 0) return 1; /* list/set/map 是单槽句柄 */
        for (i = 0; i < td->n; i++) n += ty_slots(lo, td->etys[i]);
        return n ? n : 1;
    }
    return 1;
}

/* 参数化类型只做结构性去重：kind + 元素类型序列相同即复用同一编码 */
static uint8_t ensure_agg_ty(uint8_t kind, const uint8_t *etys, uint32_t n) {
    uint32_t i;
    if (n == 0) n = 1;
    for (i = 0; i < g_ntup; i++) {
        if (g_tup[i].kind == kind && g_tup[i].n == n && memcmp(g_tup[i].etys, etys, n) == 0)
            return (uint8_t)(ATY_TUPLE_BASE + i);
    }
    if (ATY_TUPLE_BASE + g_ntup > 255) return ATY_UNKNOWN;
    if (g_ntup == g_captup) {
        g_captup = g_captup ? g_captup * 2 : 8;
        g_tup = (TupleDef *)gt_xrealloc(g_tup, sizeof(TupleDef) * g_captup);
    }
    g_tup[g_ntup].etys = (uint8_t *)gt_xmalloc(n);
    memcpy(g_tup[g_ntup].etys, etys, n);
    g_tup[g_ntup].n = n;
    g_tup[g_ntup].kind = kind;
    return (uint8_t)(ATY_TUPLE_BASE + g_ntup++);
}

static uint8_t ensure_tuple_ty(const uint8_t *etys, uint32_t n) { return ensure_agg_ty(0, etys, n); }

static uint8_t resolve_tuple_name(Lo *lo, const char *s, uint16_t line, uint16_t col);
static uint8_t resolve_container_name(Lo *lo, const char *s, uint16_t line, uint16_t col);

static uint8_t resolve_atom_name(Lo *lo, const char *nm, uint16_t line, uint16_t col) {
    int idx;
    if (strcmp(nm, "?") == 0 || strcmp(nm, "Unknown") == 0) return ATY_UNKNOWN;
    if (strcmp(nm, "i64") == 0 || strcmp(nm, "int") == 0) return ATY_I64;
    if (strcmp(nm, "bool") == 0) return ATY_BOOL;
    if (strcmp(nm, "str") == 0 || strcmp(nm, "string") == 0) return ATY_STR;
    if (strcmp(nm, "f64") == 0 || strcmp(nm, "float") == 0 || strcmp(nm, "double") == 0) return ATY_F64;
    if (strcmp(nm, "f32") == 0 || strcmp(nm, "float32") == 0) return ATY_F32;
    if (strcmp(nm, "void") == 0) return ATY_VOID;
    if (nm[0] == '(') return resolve_tuple_name(lo, nm, line, col);
    if (strncmp(nm, "list[", 5) == 0 || strncmp(nm, "set[", 4) == 0 || strncmp(nm, "map[", 4) == 0 ||
        strncmp(nm, "arr[", 4) == 0) {
        return resolve_container_name(lo, nm, line, col);
    }
    idx = find_struct_idx(lo, nm);
    if (idx >= 0) return (uint8_t)(ATY_STRUCT_BASE + idx);
    idx = find_enum_idx(lo, nm);
    if (idx >= 0) return (uint8_t)(ATY_ENUM_BASE + idx);
    lerr(lo, line, col, "E004", "未定义的类型 `%s`", nm);
    return ATY_UNKNOWN;
}

/* 解析规范化容器类型名 "list[T]" / "set[T]" / "map[K,V]" / "arr[T]" */
static uint8_t resolve_container_name(Lo *lo, const char *s, uint16_t line, uint16_t col) {
    uint8_t etys[2];
    uint32_t n = 0;
    uint8_t kind;
    const char *p;
    if (strncmp(s, "list[", 5) == 0) {
        kind = 1;
        p = s + 5;
    } else if (strncmp(s, "set[", 4) == 0) {
        kind = 2;
        p = s + 4;
    } else if (strncmp(s, "map[", 4) == 0) {
        kind = 3;
        p = s + 4;
    } else if (strncmp(s, "arr[", 4) == 0) {
        kind = 1;
        p = s + 4;
    } else {
        return ATY_UNKNOWN;
    }
    while (*p && *p != ']') {
        char nm[96];
        size_t len = 0;
        int depth = 0;
        while (*p) {
            if (depth == 0 && (*p == ']' || *p == ',' || *p == ';')) break;
            if (*p == '[' || *p == '(') depth++;
            else if (*p == ']' || *p == ')') depth--;
            if (len + 1 < sizeof(nm)) nm[len++] = *p;
            p++;
        }
        nm[len] = '\0';
        if (*p == ';') {
            while (*p && *p != ']') p++;
            break;
        }
        if (n >= 2) break;
        etys[n++] = resolve_atom_name(lo, nm, line, col);
        if (*p == ',') p++;
    }
    if (n == 0) etys[n++] = ATY_UNKNOWN;
    return ensure_agg_ty(kind, etys, n);
}

/* 解析规范化元组类型名 "(T1,T2,...)"（元素可为嵌套元组） */
static uint8_t resolve_tuple_name(Lo *lo, const char *s, uint16_t line, uint16_t col) {
    uint8_t etys[16];
    uint32_t n = 0;
    const char *p = s;
    if (*p != '(') return ATY_UNKNOWN;
    p++;
    while (*p && *p != ')') {
        char nm[96];
        size_t len = 0;
        int depth = 0;
        while (*p) {
            if (*p == ')' && depth == 0) break;
            if (*p == ',' && depth == 0) break;
            if (*p == '(') depth++;
            else if (*p == ')') depth--;
            if (len + 1 < sizeof(nm)) nm[len++] = *p;
            p++;
        }
        nm[len] = '\0';
        if (n >= 16) break;
        etys[n++] = resolve_atom_name(lo, nm, line, col);
        if (*p == ',') p++;
    }
    if (n == 0) {
        lerr(lo, line, col, "E004", "空的元组类型");
        return ATY_UNKNOWN;
    }
    return ensure_tuple_ty(etys, n);
}

/* 把 AST 里的类型名解析为类型编码（结构体/枚举 → 表序号编码，元组 → 元组表序号） */
static uint8_t resolve_type(Lo *lo, uint8_t ty, const char *name, uint16_t line, uint16_t col) {
    int idx;
    if (ty == ATY_F64 || ty == ATY_F32) g_used_floats = 1;
    if (!name) return ty;
    if (strcmp(name, "fn") == 0) return make_closure_ty(0, ATY_UNKNOWN);
    if (strncmp(name, "dyn ", 4) == 0 || strncmp(name, "dyn_", 4) == 0) {
        int ti = find_trait_idx(name + 4);
        if (ti < 0) {
            lerr(lo, line, col, "E004", "未定义的 trait `%s`", name + 4);
            return ATY_UNKNOWN;
        }
        return make_dyn_ty(ti);
    }
    if (name[0] == '(') return resolve_tuple_name(lo, name, line, col);
    if (strcmp(name, "Result") == 0 || strncmp(name, "Result[", 7) == 0) {
        idx = find_enum_idx(lo, "Result");
        if (idx >= 0) return (uint8_t)(ATY_ENUM_BASE + idx);
    }
    if (strcmp(name, "Option") == 0 || strncmp(name, "Option[", 7) == 0 || name[0] == '?') {
        const char *p = name[0] == '?' ? name + 1 : strchr(name, '[');
        uint8_t pt = ATY_UNKNOWN;
        if (p && *p == '[') p++;
        if (p && *p && *p != ']') {
            char inner[96];
            size_t len = 0;
            int depth = 0;
            while (*p && !((*p == ']' || *p == ',') && depth == 0)) {
                if (*p == '[' || *p == '(') depth++;
                else if (*p == ']' || *p == ')') depth--;
                if (len + 1 < sizeof(inner)) inner[len++] = *p;
                p++;
            }
            inner[len] = '\0';
            if (len) pt = resolve_atom_name(lo, inner, line, col);
        }
        idx = ensure_option_ty(lo, pt);
        if (idx >= 0) return (uint8_t)(ATY_ENUM_BASE + idx);
    }
    if (strncmp(name, "list[", 5) == 0 || strncmp(name, "set[", 4) == 0 || strncmp(name, "map[", 4) == 0 ||
        strncmp(name, "arr[", 4) == 0) {
        return resolve_container_name(lo, name, line, col);
    }
    idx = find_struct_idx(lo, name);
    if (idx >= 0) return (uint8_t)(ATY_STRUCT_BASE + idx);
    idx = find_enum_idx(lo, name);
    if (idx >= 0) return (uint8_t)(ATY_ENUM_BASE + idx);
    lerr(lo, line, col, "E004", "未定义的类型 `%s`", name);
    return ATY_UNKNOWN;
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

static void emit_cmp_jcc_pending(Lo *lo, int32_t a, int32_t b, GtCond cc, PList *pl);

static void emit_ret(Lo *lo, int32_t vreg /* -1 = 返回 0 */) {
    GtOperand ops[1];
    if (vreg < 0) ops[0] = gt_op_imm(0, 8);
    else ops[0] = gt_op_vreg(vreg, 8);
    emit(lo, GT_OP_RET, ops, 1);
    lo->cur_term = 1;
}

/* 聚合返回值（结构体/枚举/元组）：槽位写入堆块，返回块指针。
 * 调用方按类型槽数从该指针逐槽装载，两侧约定必须一致。 */
static void emit_ret_value(Lo *lo, int32_t v, uint8_t ty) {
    uint32_t slots, i;
    int32_t nbytes, buf;
    GtOperand call[3];
    if (!(v >= 0 && is_multi_ty(ty))) {
        emit_ret(lo, v);
        return;
    }
    slots = ty_slots(lo, ty);
    nbytes = new_vreg(lo);
    emit_move_imm(lo, nbytes, (int64_t)slots * 8);
    buf = new_vreg(lo);
    call[0] = gt_op_vreg(buf, 8);
    call[1] = gt_op_sym(gt_func_intern(lo->f, "gt_alloc"), 8);
    call[2] = gt_op_vreg(nbytes, 8);
    emit(lo, GT_OP_SAFEPOINT, NULL, 0);
    emit(lo, GT_OP_CALL, call, 3);
    for (i = 0; i < slots; i++) {
        GtOperand st[2];
        st[0] = gt_op_mem(buf, -1, 1, (int32_t)(i * 8), 8);
        st[1] = gt_op_vreg(v + (int32_t)i, 8);
        emit(lo, GT_OP_STORE, st, 2);
    }
    emit_ret(lo, buf);
}

/* ---------------- 闭包 ----------------
 * 闭包值 = 堆块句柄：slot0 = 函数指针，slot1.. = 按值捕获的变量快照。
 * 被捕获的变量在闭包函数入口从 env 逐槽装载为局部变量（文档 7.3）。 */

typedef struct NameSet {
    char **v;
    uint32_t n, cap;
} NameSet;

static Var *lookup_var(Lo *lo, const char *name);
static int32_t call_rt1(Lo *lo, const char *sym, int32_t a);

static void ns_add(NameSet *s, const char *name) {
    uint32_t i;
    if (!name || !name[0]) return;
    for (i = 0; i < s->n; i++) {
        if (strcmp(s->v[i], name) == 0) return;
    }
    if (s->n == s->cap) {
        s->cap = s->cap ? s->cap * 2 : 8;
        s->v = (char **)gt_xrealloc(s->v, sizeof(char *) * s->cap);
    }
    s->v[s->n++] = gt_xstrdup(name);
}

static void ns_free(NameSet *s) {
    uint32_t i;
    for (i = 0; i < s->n; i++) free(s->v[i]);
    free(s->v);
    s->v = NULL;
    s->n = s->cap = 0;
}

static void walk_stmt_names(AstStmt *s, NameSet *out);
static void walk_expr_names(AstExpr *e, NameSet *out);

static void walk_body_names(AstStmt **body, uint32_t n, NameSet *out) {
    uint32_t i;
    for (i = 0; i < n; i++) walk_stmt_names(body[i], out);
}

static void walk_expr_names(AstExpr *e, NameSet *out) {
    uint32_t i;
    if (!e) return;
    switch ((AstExprKind)e->kind) {
    case AX_IDENT:
        ns_add(out, e->u.ident.name);
        break;
    case AX_UNARY:
        walk_expr_names(e->u.un.sub, out);
        break;
    case AX_BINARY:
        walk_expr_names(e->u.bin.l, out);
        walk_expr_names(e->u.bin.r, out);
        break;
    case AX_CALL:
        walk_expr_names(e->u.call.callee, out);
        for (i = 0; i < e->u.call.nargs; i++) walk_expr_names(e->u.call.args[i], out);
        break;
    case AX_IF:
        for (i = 0; i < e->u.ifx.nbranch; i++) {
            walk_expr_names(e->u.ifx.branches[i].cond, out);
            walk_body_names(e->u.ifx.branches[i].body, e->u.ifx.branches[i].nbody, out);
        }
        walk_body_names(e->u.ifx.else_body, e->u.ifx.nelse, out);
        break;
    case AX_FIELD:
        walk_expr_names(e->u.field.base, out);
        break;
    case AX_STRUCTLIT:
        for (i = 0; i < e->u.slit.nfields; i++) walk_expr_names(e->u.slit.vals[i], out);
        break;
    case AX_ENUMVAL:
        for (i = 0; i < e->u.eval.nargs; i++) walk_expr_names(e->u.eval.args[i], out);
        break;
    case AX_MATCH:
        walk_expr_names(e->u.match.subj, out);
        for (i = 0; i < e->u.match.narms; i++) {
            walk_body_names(e->u.match.arms[i].body, e->u.match.arms[i].nbody, out);
        }
        break;
    case AX_INDEX:
        walk_expr_names(e->u.index.base, out);
        walk_expr_names(e->u.index.index, out);
        break;
    case AX_SLICE:
        walk_expr_names(e->u.slice.base, out);
        walk_expr_names(e->u.slice.lo, out);
        walk_expr_names(e->u.slice.hi, out);
        break;
    case AX_TUPLE:
        for (i = 0; i < e->u.tup.n; i++) walk_expr_names(e->u.tup.elems[i], out);
        break;
    case AX_LISTLIT:
        for (i = 0; i < e->u.list.n; i++) walk_expr_names(e->u.list.elems[i], out);
        break;
    case AX_COMPREH:
        walk_expr_names(e->u.comp.expr, out);
        walk_expr_names(e->u.comp.iter, out);
        walk_expr_names(e->u.comp.cond, out);
        break;
    case AX_RANGE:
        walk_expr_names(e->u.rng.lo, out);
        walk_expr_names(e->u.rng.hi, out);
        break;
    case AX_TRYPROP:
        walk_expr_names(e->u.tryp.sub, out);
        break;
    case AX_CLOSURE:
        if (e->u.clos) walk_body_names(e->u.clos->body, e->u.clos->nbody, out);
        break;
    default:
        break;
    }
}

static void walk_stmt_names(AstStmt *s, NameSet *out) {
    uint32_t i;
    if (!s) return;
    switch ((AstStmtKind)s->kind) {
    case AS_LET:
    case AS_CONST:
        walk_expr_names(s->u.let.init, out);
        break;
    case AS_ASSIGN:
        if (s->u.assign.index) {
            ns_add(out, s->u.assign.name);
            walk_expr_names(s->u.assign.index, out);
        }
        walk_expr_names(s->u.assign.value, out);
        break;
    case AS_IF:
        walk_expr_names(s->u.ifs.cond, out);
        walk_body_names(s->u.ifs.body, s->u.ifs.nbody, out);
        walk_body_names(s->u.ifs.else_body, s->u.ifs.nelse, out);
        break;
    case AS_WHILE:
        walk_expr_names(s->u.whiles.cond, out);
        walk_body_names(s->u.whiles.body, s->u.whiles.nbody, out);
        break;
    case AS_LOOP:
        walk_expr_names(s->u.loops.count, out);
        walk_body_names(s->u.loops.body, s->u.loops.nbody, out);
        break;
    case AS_FOR:
        walk_expr_names(s->u.fors.lo, out);
        walk_expr_names(s->u.fors.hi, out);
        walk_body_names(s->u.fors.body, s->u.fors.nbody, out);
        walk_body_names(s->u.fors.else_body, s->u.fors.nelse, out);
        break;
    case AS_DOWHILE:
        walk_body_names(s->u.dowhile.body, s->u.dowhile.nbody, out);
        walk_expr_names(s->u.dowhile.cond, out);
        break;
    case AS_RETURN:
        walk_expr_names(s->u.ret.value, out);
        break;
    case AS_BLOCK:
        walk_body_names(s->u.block.body, s->u.block.nbody, out);
        break;
    case AS_IFLET:
        walk_expr_names(s->u.iflet.subj, out);
        walk_body_names(s->u.iflet.body, s->u.iflet.nbody, out);
        walk_body_names(s->u.iflet.else_body, s->u.iflet.nelse, out);
        break;
    case AS_WHILELET:
        walk_expr_names(s->u.whilelet.subj, out);
        walk_body_names(s->u.whilelet.body, s->u.whilelet.nbody, out);
        break;
    case AS_EXPR:
        walk_expr_names(s->u.expr, out);
        break;
    case AS_LETTUP:
        walk_expr_names(s->u.lettup.init, out);
        break;
    case AS_MULTI:
        for (i = 0; i < s->u.multi.nvals; i++) walk_expr_names(s->u.multi.vals[i], out);
        break;
    case AS_DEFER:
        walk_expr_names(s->u.deferx, out);
        break;
    case AS_TRY:
        walk_body_names(s->u.tryx.body, s->u.tryx.nbody, out);
        walk_body_names(s->u.tryx.expt_body, s->u.tryx.nexpt, out);
        walk_body_names(s->u.tryx.fily_body, s->u.tryx.nfily, out);
        break;
    case AS_THROW:
        walk_expr_names(s->u.throwx, out);
        break;
    default:
        break;
    }
}

/* 生成函数值（顶层函数名作一等值，文档 7.4） */
static int32_t make_fn_value(Lo *lo, const char *name, uint8_t ret_ty, uint32_t nparams, uint8_t *ty) {
    uint32_t nbytes = new_vreg(lo);
    int32_t h, fp;
    GtOperand st[2];
    GtOperand ad[2];
    emit_move_imm(lo, nbytes, 8);
    h = call_rt1(lo, "gt_alloc", nbytes);
    fp = new_vreg(lo);
    ad[0] = gt_op_vreg(fp, 8);
    ad[1] = gt_op_sym(gt_func_intern(lo->f, name), 8);
    emit(lo, GT_OP_ADDR, ad, 2);
    st[0] = gt_op_mem(h, -1, 1, 0, 8);
    st[1] = gt_op_vreg(fp, 8);
    emit(lo, GT_OP_STORE, st, 2);
    *ty = make_closure_ty(nparams, ret_ty);
    return h;
}

/* 闭包字面量：捕获自由变量快照并生成堆块 */
static int32_t lower_closure(Lo *lo, AstExpr *e, uint8_t *ty) {
    AstFunc *f = e->u.clos;
    NameSet set;
    uint32_t i, ncap = 0;
    char **capnames;
    uint8_t *capty;
    int32_t *capv;
    uint32_t nbytes_v;
    int32_t h, fp;
    GtOperand st[2];
    GtOperand ad[2];
    uint8_t ret = ATY_UNKNOWN;

    memset(&set, 0, sizeof(set));
    walk_body_names(f->body, f->nbody, &set);
    capnames = (char **)gt_xcalloc(set.n ? set.n : 1, sizeof(char *));
    capty = (uint8_t *)gt_xcalloc(set.n ? set.n : 1, 1);
    capv = (int32_t *)gt_xmalloc(sizeof(int32_t) * (set.n ? set.n : 1));
    for (i = 0; i < set.n; i++) {
        Var *v = lookup_var(lo, set.v[i]);
        if (!v) continue;
        if (is_multi_ty(v->ty)) {
            lerr(lo, e->line, e->col, "E203", "闭包暂不支持捕获聚合变量 `%s`", set.v[i]);
            continue;
        }
        capnames[ncap] = gt_xstrdup(set.v[i]);
        capty[ncap] = v->ty;
        capv[ncap] = v->vreg;
        ncap++;
    }
    ns_free(&set);
    if (f->has_ret) ret = resolve_type(lo, f->ret_ty, f->ret_tyname, f->line, 1);
    /* 所有权转移给 AST（随 gt_ast_program_free 释放） */
    f->capnames = capnames;
    f->capty = capty;
    f->ncap = ncap;
    nbytes_v = new_vreg(lo);
    emit_move_imm(lo, nbytes_v, (int64_t)(ncap + 1) * 8);
    h = call_rt1(lo, "gt_alloc", nbytes_v);
    fp = new_vreg(lo);
    ad[0] = gt_op_vreg(fp, 8);
    ad[1] = gt_op_sym(gt_func_intern(lo->f, f->name), 8);
    emit(lo, GT_OP_ADDR, ad, 2);
    st[0] = gt_op_mem(h, -1, 1, 0, 8);
    st[1] = gt_op_vreg(fp, 8);
    emit(lo, GT_OP_STORE, st, 2);
    for (i = 0; i < ncap; i++) {
        st[0] = gt_op_mem(h, -1, 1, (int32_t)((i + 1) * 8), 8);
        st[1] = gt_op_vreg(capv[i], 8);
        emit(lo, GT_OP_STORE, st, 2);
    }
    free(capv);
    queue_closure(f);
    *ty = make_closure_ty(f->nparams - 1, ret);
    return h;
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
    case AX_FLOAT:
        g_used_floats = 1;
        *out = f64_to_bits(e->u.fval);
        *ty = ATY_F64;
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
        if (e->u.un.op == AU_NEG && ta == ATY_F64) {
            *out = (int64_t)((uint64_t)a ^ 0x8000000000000000ull);
            *ty = ATY_F64;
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

/* 返回前按 LIFO 执行 defer 表达式（文档 6.10） */
static void emit_defers(Lo *lo) {
    uint32_t i = lo->ndefers;
    while (i > 0) {
        uint8_t t = ATY_UNKNOWN;
        AstExpr *e = lo->defers[--i];
        lower_expr(lo, e, &t);
    }
}

/* 返回前执行所有已进入的 fily（内层优先），再执行 defer */
static void emit_exit_handlers(Lo *lo) {
    int i;
    for (i = lo->nfilys - 1; i >= 0; i--) lower_body(lo, lo->filys[i].body, lo->filys[i].n, 1);
    emit_defers(lo);
}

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
            lerr(lo, rhs->line, rhs->col, "E201", "逻辑运算符要求 bool，实际是 %s", ty_name(lo, rt));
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

/* ---------------- 浮点 ---------------- */

static int64_t f64_to_bits(double d) {
    int64_t b;
    memcpy(&b, &d, sizeof(b));
    return b;
}

static bool is_float_ty(uint8_t t) { return t == ATY_F64 || t == ATY_F32; }

static int32_t call_rt0(Lo *lo, const char *sym) {
    GtOperand ops[2];
    int32_t dst = new_vreg(lo);
    ops[0] = gt_op_vreg(dst, 8);
    ops[1] = gt_op_sym(gt_func_intern(lo->f, sym), 8);
    emit(lo, GT_OP_SAFEPOINT, NULL, 0);
    emit(lo, GT_OP_CALL, ops, 2);
    return dst;
}

static int32_t call_rt1(Lo *lo, const char *sym, int32_t a) {
    GtOperand ops[3];
    int32_t dst = new_vreg(lo);
    ops[0] = gt_op_vreg(dst, 8);
    ops[1] = gt_op_sym(gt_func_intern(lo->f, sym), 8);
    ops[2] = gt_op_vreg(a, 8);
    emit(lo, GT_OP_SAFEPOINT, NULL, 0);
    emit(lo, GT_OP_CALL, ops, 3);
    return dst;
}

static int32_t call_rt2(Lo *lo, const char *sym, int32_t a, int32_t b) {
    GtOperand ops[4];
    int32_t dst = new_vreg(lo);
    ops[0] = gt_op_vreg(dst, 8);
    ops[1] = gt_op_sym(gt_func_intern(lo->f, sym), 8);
    ops[2] = gt_op_vreg(a, 8);
    ops[3] = gt_op_vreg(b, 8);
    emit(lo, GT_OP_SAFEPOINT, NULL, 0);
    emit(lo, GT_OP_CALL, ops, 4);
    return dst;
}

static int32_t call_rt3(Lo *lo, const char *sym, int32_t a, int32_t b, int32_t c) {
    GtOperand ops[5];
    int32_t dst = new_vreg(lo);
    ops[0] = gt_op_vreg(dst, 8);
    ops[1] = gt_op_sym(gt_func_intern(lo->f, sym), 8);
    ops[2] = gt_op_vreg(a, 8);
    ops[3] = gt_op_vreg(b, 8);
    ops[4] = gt_op_vreg(c, 8);
    emit(lo, GT_OP_SAFEPOINT, NULL, 0);
    emit(lo, GT_OP_CALL, ops, 5);
    return dst;
}

/* 数值隐式转换：int/bool → f64/f32，f32 ↔ f64；不改变整数/字符串类型 */
static int32_t coerce_num(Lo *lo, int32_t v, uint8_t from, uint8_t to, int *ok) {
    if (ok) *ok = 1;
    if (from == to || from == ATY_UNKNOWN || to == ATY_UNKNOWN) return v;
    if ((from == ATY_I64 || from == ATY_BOOL) && to == ATY_F64) {
        g_used_floats = 1;
        return call_rt1(lo, "__gt_i2f64", v);
    }
    if ((from == ATY_I64 || from == ATY_BOOL) && to == ATY_F32) {
        g_used_floats = 1;
        return call_rt1(lo, "__gt_i2f32", v);
    }
    if (from == ATY_F32 && to == ATY_F64) return call_rt1(lo, "__gt_f32_f64", v);
    if (from == ATY_F64 && to == ATY_F32) return call_rt1(lo, "__gt_f64_f32", v);
    if (to == ATY_DEC) {
        if (from == ATY_I64 || from == ATY_BOOL) return call_rt1(lo, "__gt_dec_from_int", v);
        if (from == ATY_F64) {
            g_used_floats = 1;
            return call_rt1(lo, "__gt_dec_from_f64", v);
        }
        if (from == ATY_STR) return call_rt1(lo, "__gt_dec_parse", v);
    }
    if (from == ATY_DEC && to == ATY_F64) return call_rt1(lo, "__gt_dec_f64", v);
    if (from == ATY_DEC && to == ATY_I64) return call_rt1(lo, "__gt_dec_i", v);
    if (ok) *ok = 0;
    return v;
}

static const char *float_bin_sym(uint8_t ty, AstBinOp op) {
    bool f32 = (ty == ATY_F32);
    switch (op) {
    case AB_ADD: return f32 ? "__gt_f32_add" : "__gt_f64_add";
    case AB_SUB: return f32 ? "__gt_f32_sub" : "__gt_f64_sub";
    case AB_MUL: return f32 ? "__gt_f32_mul" : "__gt_f64_mul";
    case AB_DIV: return f32 ? "__gt_f32_div" : "__gt_f64_div";
    case AB_IDIV: return f32 ? "__gt_f32_floordiv" : "__gt_f64_floordiv";
    default: return NULL;
    }
}

static const char *float_cmp_sym(uint8_t ty, AstBinOp op) {
    bool f32 = (ty == ATY_F32);
    switch (op) {
    case AB_EQ: return f32 ? "__gt_f32_eq" : "__gt_f64_eq";
    case AB_NE: return f32 ? "__gt_f32_ne" : "__gt_f64_ne";
    case AB_LT: return f32 ? "__gt_f32_lt" : "__gt_f64_lt";
    case AB_LE: return f32 ? "__gt_f32_le" : "__gt_f64_le";
    case AB_GT: return f32 ? "__gt_f32_gt" : "__gt_f64_gt";
    default: return f32 ? "__gt_f32_ge" : "__gt_f64_ge";
    }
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

/* -------------------- 结构体 --------------------
 * 结构体值用一段连续的 vreg 表示：字段 i 存于 base + i。
 * 变量持有 base；字面量也分配一段连续 vreg，整体赋值按字段逐个 MOV。 */

static int32_t alloc_fields(Lo *lo, uint32_t n) {
    int32_t base = new_vreg(lo);
    uint32_t i;
    for (i = 1; i < n; i++) new_vreg(lo);
    return base;
}

/* 枚举族兼容值补齐到目标类型的槽数（None 等短载荷高位补 0） */
static int32_t widen_slots(Lo *lo, int32_t v, uint8_t srcty, uint8_t dstty) {
    uint32_t i, slots = ty_slots(lo, dstty);
    uint32_t ss = srcty != ATY_UNKNOWN ? ty_slots(lo, srcty) : slots;
    int32_t nv = alloc_fields(lo, slots);
    for (i = 0; i < slots; i++) {
        if (i < ss) emit_move(lo, nv + (int32_t)i, v + (int32_t)i);
        else emit_move_imm(lo, nv + (int32_t)i, 0);
    }
    return nv;
}

/* 同一 Option/Result 族里最宽的槽数（用于合并 if/match 分支时的目标容量） */
static uint32_t enum_family_max_slots(Lo *lo, uint8_t t) {
    EnumDef *e = enum_def_of_ty(lo, t);
    uint32_t i, best = 0, len;
    if (!e) return 0;
    len = (uint32_t)strcspn(e->name, "[");
    for (i = 0; i < lo->nenums; i++) {
        uint32_t s;
        if (strncmp(lo->enums[i].name, e->name, len) != 0) continue;
        s = 1 + lo->enums[i].max_payload;
        if (s > best) best = s;
    }
    return best;
}

/* 把分支聚合值 v（类型 bt）合并到 if/match 的聚合目标块，槽数不足补 0 */
static void agg_merge(Lo *lo, int32_t *agg_dst, uint8_t *agg_ty, uint32_t *agg_slots, int32_t v, uint8_t bt,
                      uint16_t line, uint16_t col, const char *what) {
    uint32_t k, ss = ty_slots(lo, bt);
    if (*agg_dst < 0) {
        uint32_t slots = ss;
        if (ATY_IS_ENUM(bt)) {
            uint32_t fm = enum_family_max_slots(lo, bt);
            if (fm > slots) slots = fm;
        }
        *agg_slots = slots;
        *agg_dst = alloc_fields(lo, slots);
        *agg_ty = bt;
    }
    if (bt != *agg_ty) {
        if (!enum_family_compat(lo, bt, *agg_ty)) {
            lerr(lo, line, col, "E201", "%s 各分支类型不一致", what);
            return;
        }
        if (ss > ty_slots(lo, *agg_ty)) *agg_ty = bt;
        if (ss > *agg_slots) {
            lerr(lo, line, col, "E201", "%s 分支值槽数超出合并目标", what);
            return;
        }
    }
    for (k = 0; k < *agg_slots; k++) {
        if (k < ss) emit_move(lo, *agg_dst + (int32_t)k, v + (int32_t)k);
        else emit_move_imm(lo, *agg_dst + (int32_t)k, 0);
    }
}

static void emit_field_default(Lo *lo, int32_t reg, uint8_t ty) {
    if (ty == ATY_STR) emit_move(lo, reg, lower_str_lit(lo, ""));
    else emit_move_imm(lo, reg, 0);
}

static int32_t lower_struct_lit(Lo *lo, AstExpr *e, uint8_t *ty) {
    int idx = find_struct_idx(lo, e->u.slit.name);
    StructDef *sd;
    int32_t base;
    uint32_t i;
    if (idx < 0) {
        lerr(lo, e->line, e->col, "E102", "未定义的结构体 `%s`", e->u.slit.name);
        *ty = ATY_UNKNOWN;
        base = new_vreg(lo);
        emit_move_imm(lo, base, 0);
        return base;
    }
    sd = &lo->structs[idx];
    base = alloc_fields(lo, sd->nfields);
    for (i = 0; i < sd->nfields; i++) emit_field_default(lo, base + (int32_t)i, sd->ftypes[i]);
    for (i = 0; i < e->u.slit.nfields; i++) {
        int fi = field_index(sd, e->u.slit.fnames[i]);
        uint8_t vt = ATY_UNKNOWN;
        int32_t v;
        if (fi < 0) {
            lerr(lo, e->u.slit.vals[i]->line, e->u.slit.vals[i]->col, "E102", "结构体 `%s` 没有字段 `%s`",
                 sd->name, e->u.slit.fnames[i]);
            continue;
        }
        v = lower_expr(lo, e->u.slit.vals[i], &vt);
        if (vt != ATY_UNKNOWN && vt != sd->ftypes[fi]) {
            int ok = 0;
            int32_t cv = coerce_num(lo, v, vt, sd->ftypes[fi], &ok);
            if (ok) {
                v = cv;
                vt = sd->ftypes[fi];
            } else {
                lerr(lo, e->u.slit.vals[i]->line, e->u.slit.vals[i]->col, "E202",
                     "字段 `%s.%s` 期望 %s，实际是 %s", sd->name, sd->fnames[fi],
                     ty_name(lo, sd->ftypes[fi]), ty_name(lo, vt));
                continue;
            }
        }
        emit_move(lo, base + (int32_t)fi, v);
    }
    *ty = (uint8_t)(ATY_STRUCT_BASE + idx);
    return base;
}

/* put(struct)：输出 `Name { f: v, ... }` */
static void print_struct(Lo *lo, int32_t base, uint8_t ty) {
    StructDef *sd = struct_def_of_ty(lo, ty);
    uint32_t i;
    char buf[256];
    if (!sd) return;
    call_void1(lo, "__gt_puts", lower_str_lit(lo, sd->name));
    call_void1(lo, "__gt_puts", lower_str_lit(lo, " { "));
    for (i = 0; i < sd->nfields; i++) {
        if (i) call_void1(lo, "__gt_puts", lower_str_lit(lo, ", "));
        snprintf(buf, sizeof(buf), "%s: ", sd->fnames[i]);
        call_void1(lo, "__gt_puts", lower_str_lit(lo, buf));
        if (sd->ftypes[i] == ATY_STR) call_void1(lo, "__gt_puts", base + (int32_t)i);
        else if (sd->ftypes[i] == ATY_BOOL) print_bool(lo, base + (int32_t)i);
        else if (sd->ftypes[i] == ATY_F64) call_void1(lo, "__gt_putf64", base + (int32_t)i);
        else if (sd->ftypes[i] == ATY_F32) call_void1(lo, "__gt_putf32", base + (int32_t)i);
        else call_void1(lo, "__gt_puti", base + (int32_t)i);
    }
    call_void1(lo, "__gt_puts", lower_str_lit(lo, " }"));
}

/* -------------------- 枚举 --------------------
 * 枚举值占 1 + max_payload 个连续 vreg：base 为 tag，载荷在 base+1+i。
 * 载荷按槽扁平化（结构体/元组载荷占多槽）。 */

static void print_value(Lo *lo, int32_t v, uint8_t ty);

static void emit_default_value(Lo *lo, int32_t base, uint8_t ty) {
    StructDef *sd = struct_def_of_ty(lo, ty);
    TupleDef *td = tuple_def_of_ty(ty);
    uint32_t i;
    if (sd) {
        for (i = 0; i < sd->nfields; i++) emit_field_default(lo, base + (int32_t)i, sd->ftypes[i]);
        return;
    }
    if (td) {
        uint32_t off = 0;
        for (i = 0; i < td->n; i++) {
            emit_default_value(lo, base + (int32_t)off, td->etys[i]);
            off += ty_slots(lo, td->etys[i]);
        }
        return;
    }
    for (i = 0; i < ty_slots(lo, ty); i++) emit_move_imm(lo, base + (int32_t)i, 0);
}

/* 元组字面量：元素按顺序求值并扁平复制到连续槽 */
static int32_t lower_tuple(Lo *lo, AstExpr *e, uint8_t *ty) {
    uint32_t i, k, off = 0, slots;
    uint32_t n = e->u.tup.n;
    uint8_t *etys = (uint8_t *)gt_xcalloc(n ? n : 1, 1);
    int32_t *vals = (int32_t *)gt_xmalloc(sizeof(int32_t) * (n ? n : 1));
    int32_t base;
    uint8_t t;
    for (i = 0; i < n; i++) {
        uint8_t et = ATY_UNKNOWN;
        vals[i] = lower_expr(lo, e->u.tup.elems[i], &et);
        if (et == ATY_VOID) {
            lerr(lo, e->u.tup.elems[i]->line, e->u.tup.elems[i]->col, "E201", "元组元素不能是 void");
            et = ATY_I64;
        }
        etys[i] = et;
    }
    t = ensure_tuple_ty(etys, n);
    if (t == ATY_UNKNOWN) {
        lerr(lo, e->line, e->col, "E004", "元组类型过多");
        free(etys);
        free(vals);
        *ty = ATY_UNKNOWN;
        base = new_vreg(lo);
        emit_move_imm(lo, base, 0);
        return base;
    }
    slots = ty_slots(lo, t);
    base = alloc_fields(lo, slots);
    for (i = 0; i < n; i++) {
        uint32_t es = ty_slots(lo, etys[i]);
        for (k = 0; k < es; k++) emit_move(lo, base + (int32_t)(off + k), vals[i] + (int32_t)k);
        off += es;
    }
    free(etys);
    free(vals);
    *ty = t;
    return base;
}

/* 容器元素暂时只能是单槽标量/句柄 */
static int cont_elem_ok(Lo *lo, uint8_t t, uint16_t line, uint16_t col) {
    if (is_multi_ty(t)) {
        lerr(lo, line, col, "E203", "容器元素暂不支持聚合类型（%s）", ty_name(lo, t));
        return 0;
    }
    return 1;
}

/* 列表字面量：[a, b, c] → 新列表 + 逐个 push */
static int32_t lower_list_lit(Lo *lo, AstExpr *e, uint8_t *ty) {
    uint32_t i, n = e->u.list.n;
    uint8_t et = ATY_UNKNOWN, lt;
    int32_t h;
    int32_t *vals = (int32_t *)gt_xmalloc(sizeof(int32_t) * (n ? n : 1));
    for (i = 0; i < n; i++) {
        uint8_t t = ATY_UNKNOWN;
        vals[i] = lower_expr(lo, e->u.list.elems[i], &t);
        if (t == ATY_VOID) {
            lerr(lo, e->u.list.elems[i]->line, e->u.list.elems[i]->col, "E201", "列表元素不能是 void");
            t = ATY_I64;
        }
        if (!cont_elem_ok(lo, t, e->u.list.elems[i]->line, e->u.list.elems[i]->col)) continue;
        if (et == ATY_UNKNOWN) {
            et = t;
        } else if (t != ATY_UNKNOWN && t != et) {
            int ok = 0;
            int32_t cv = coerce_num(lo, vals[i], t, et, &ok);
            if (ok) {
                vals[i] = cv;
            } else {
                lerr(lo, e->u.list.elems[i]->line, e->u.list.elems[i]->col, "E202",
                     "列表元素类型不一致：%s ← %s", ty_name(lo, et), ty_name(lo, t));
                et = ATY_UNKNOWN;
            }
        }
    }
    lt = ensure_agg_ty(1, &et, 1);
    h = call_rt0(lo, "__gt_list_new");
    for (i = 0; i < n; i++) call_rt2(lo, "__gt_list_push", h, vals[i]);
    free(vals);
    *ty = lt;
    return h;
}

/* 组合推导式的元素入列（含元素类型合并） */
static void comp_push(Lo *lo, int32_t h, AstExpr *expr, uint8_t *et) {
    uint8_t t = ATY_UNKNOWN;
    int32_t v = lower_expr(lo, expr, &t);
    if (!cont_elem_ok(lo, t, expr->line, expr->col)) return;
    if (*et == ATY_UNKNOWN) {
        *et = t;
    } else if (t != ATY_UNKNOWN && t != *et) {
        int ok = 0;
        int32_t cv = coerce_num(lo, v, t, *et, &ok);
        if (ok) {
            v = cv;
        } else {
            lerr(lo, expr->line, expr->col, "E202", "列表推导元素类型不一致：%s ← %s", ty_name(lo, *et),
                 ty_name(lo, t));
        }
    }
    call_rt2(lo, "__gt_list_push", h, v);
}

/* 推导式元素：可选 if 过滤后再入列 */
static void comp_push_guarded(Lo *lo, int32_t h, AstExpr *e, uint8_t *et) {
    if (!e->u.comp.cond) {
        comp_push(lo, h, e->u.comp.expr, et);
        return;
    }
    {
        uint8_t ct = ATY_UNKNOWN;
        int32_t c = lower_expr(lo, e->u.comp.cond, &ct);
        PList skip;
        uint32_t then_b, after_b;
        memset(&skip, 0, sizeof(skip));
        then_b = mkblock(lo);
        emit_jcc_pending(lo, GT_CC_E, c, &skip);
        gb(lo, then_b);
        comp_push(lo, h, e->u.comp.expr, et);
        after_b = mkblock(lo);
        if (!lo->cur_term) emit_jmp(lo, after_b);
        plist_patch(lo, &skip, after_b);
        gb(lo, after_b);
    }
}

/* 列表推导：[expr for v in iter (if cond)] */
static int32_t lower_compreh(Lo *lo, AstExpr *e, uint8_t *ty) {
    int32_t h = call_rt0(lo, "__gt_list_new");
    uint8_t et = ATY_UNKNOWN;
    uint32_t cond_b, body_b, step_b, end_b;
    int32_t i_v;
    push_scope(lo);
    if (e->u.comp.iter->kind == AX_RANGE) {
        uint8_t t1 = ATY_UNKNOWN, t2 = ATY_UNKNOWN;
        int32_t lo_v = lower_expr(lo, e->u.comp.iter->u.rng.lo, &t1);
        int32_t hi_v = lower_expr(lo, e->u.comp.iter->u.rng.hi, &t2);
        PList endp;
        memset(&endp, 0, sizeof(endp));
        i_v = new_vreg(lo);
        emit_move(lo, i_v, lo_v);
        declare_var(lo, e->u.comp.var, i_v, ATY_I64, 1);
        cond_b = mkblock(lo);
        body_b = mkblock(lo);
        emit_jmp(lo, cond_b);
        gb(lo, cond_b);
        {
            emit_cmp_jcc_pending(lo, i_v, hi_v, GT_CC_GE, &endp);
        }
        gb(lo, body_b);
        comp_push_guarded(lo, h, e, &et);
        step_b = mkblock(lo);
        end_b = mkblock(lo);
        if (!lo->cur_term) emit_jmp(lo, step_b);
        gb(lo, step_b);
        {
            int32_t one = new_vreg(lo);
            emit_move_imm(lo, one, 1);
            emit_bin(lo, GT_OP_ADD, i_v, i_v, one);
        }
        emit_jmp(lo, cond_b);
        gb(lo, end_b);
        plist_patch(lo, &endp, end_b);
    } else {
        uint8_t it = ATY_UNKNOWN;
        int32_t src = lower_expr(lo, e->u.comp.iter, &it);
        const char *lenfn = NULL, *getfn = NULL;
        uint8_t elem = ATY_UNKNOWN;
        int32_t n, slot;
        PList endp;
        memset(&endp, 0, sizeof(endp));
        if (it == ATY_STR) {
            lenfn = "__gt_str_len";
            getfn = "__gt_str_index";
            elem = ATY_I64;
        } else if (is_list_ty(it)) {
            lenfn = "__gt_list_len";
            getfn = "__gt_list_get";
            elem = cont_elem_ty(it);
        } else if (is_set_ty(it)) {
            lenfn = "__gt_set_len";
            getfn = "__gt_set_at";
            elem = cont_elem_ty(it);
        } else if (is_map_ty(it)) {
            lenfn = "__gt_map_len";
            getfn = "__gt_map_key_at";
            elem = map_key_ty(it);
        } else {
            lerr(lo, e->u.comp.iter->line, e->u.comp.iter->col, "E205", "不可遍历的类型：%s",
                 ty_name(lo, it));
            pop_scope(lo);
            *ty = ensure_agg_ty(1, &et, 1);
            return h;
        }
        n = call_rt1(lo, lenfn, src);
        i_v = new_vreg(lo);
        emit_move_imm(lo, i_v, 0);
        slot = new_vreg(lo);
        declare_var(lo, e->u.comp.var, slot, elem == ATY_UNKNOWN ? ATY_I64 : elem, 0);
        cond_b = mkblock(lo);
        body_b = mkblock(lo);
        emit_jmp(lo, cond_b);
        gb(lo, cond_b);
        {
            emit_cmp_jcc_pending(lo, i_v, n, GT_CC_GE, &endp);
        }
        gb(lo, body_b);
        emit_move(lo, slot, call_rt2(lo, getfn, src, i_v));
        comp_push_guarded(lo, h, e, &et);
        step_b = mkblock(lo);
        end_b = mkblock(lo);
        if (!lo->cur_term) emit_jmp(lo, step_b);
        gb(lo, step_b);
        {
            int32_t one = new_vreg(lo);
            emit_move_imm(lo, one, 1);
            emit_bin(lo, GT_OP_ADD, i_v, i_v, one);
        }
        emit_jmp(lo, cond_b);
        gb(lo, end_b);
        plist_patch(lo, &endp, end_b);
    }
    pop_scope(lo);
    *ty = ensure_agg_ty(1, &et, 1);
    return h;
}

static int32_t lower_enum_val(Lo *lo, AstExpr *e, uint8_t *ty) {
    int ei = find_enum_idx(lo, e->u.eval.ename);
    EnumDef *ed;
    int vi;
    VariantDef *vd;
    int32_t base;
    uint32_t i, slots;
    if (ei < 0) {
        lerr(lo, e->line, e->col, "E102", "未定义的枚举 `%s`", e->u.eval.ename);
        *ty = ATY_UNKNOWN;
        base = new_vreg(lo);
        emit_move_imm(lo, base, 0);
        return base;
    }
    ed = &lo->enums[ei];
    vi = enum_variant_index(ed, e->u.eval.vname);
    if (vi < 0) {
        lerr(lo, e->line, e->col, "E102", "枚举 `%s` 没有变体 `%s`", ed->name, e->u.eval.vname);
        *ty = ATY_UNKNOWN;
        base = new_vreg(lo);
        emit_move_imm(lo, base, 0);
        return base;
    }
    vd = &ed->variants[vi];
    if (e->u.eval.nargs != vd->nparams) {
        lerr(lo, e->line, e->col, "E601", "变体 `%s::%s` 需要 %u 个载荷，实际 %u 个", ed->name, vd->name,
             (unsigned)vd->nparams, (unsigned)e->u.eval.nargs);
    }
    slots = 1 + ed->max_payload;
    base = alloc_fields(lo, slots);
    emit_move_imm(lo, base, vi);
    for (i = 1; i < slots; i++) emit_move_imm(lo, base + (int32_t)i, 0);
    {
        uint32_t off = 1;
        for (i = 0; i < e->u.eval.nargs && i < vd->nparams; i++) {
            uint8_t at = ATY_UNKNOWN;
            uint32_t es = ty_slots(lo, vd->ptypes[i]);
            uint32_t k;
            int32_t v = lower_expr(lo, e->u.eval.args[i], &at);
            if (at != ATY_UNKNOWN && at != vd->ptypes[i]) {
                int ok = 0;
                int32_t cv = coerce_num(lo, v, at, vd->ptypes[i], &ok);
                if (ok) {
                    v = cv;
                    at = vd->ptypes[i];
                } else {
                    lerr(lo, e->u.eval.args[i]->line, e->u.eval.args[i]->col, "E602",
                         "载荷 %u 期望 %s，实际是 %s", (unsigned)(i + 1), ty_name(lo, vd->ptypes[i]),
                         ty_name(lo, at));
                    off += es;
                    continue;
                }
            }
            for (k = 0; k < es; k++) emit_move(lo, base + (int32_t)(off + k), v + (int32_t)k);
            off += es;
        }
    }
    *ty = (uint8_t)(ATY_ENUM_BASE + ei);
    return base;
}

static void print_enum(Lo *lo, int32_t base, uint8_t ty) {
    EnumDef *ed = enum_def_of_ty(lo, ty);
    PList end_pl;
    uint32_t i, j;
    char buf[256];
    if (!ed) return;
    memset(&end_pl, 0, sizeof(end_pl));
    for (i = 0; i < ed->nvariants; i++) {
        VariantDef *vd = &ed->variants[i];
        PList fail_pl;
        uint32_t then_b;
        int32_t tag_v, cond;
        memset(&fail_pl, 0, sizeof(fail_pl));
        tag_v = new_vreg(lo);
        emit_move_imm(lo, tag_v, (int64_t)i);
        cond = lower_compare(lo, AB_EQ, base, tag_v);
        then_b = mkblock(lo);
        emit_jcc_pending(lo, GT_CC_E, cond, &fail_pl);
        gb(lo, then_b);
        {
            size_t dl = strcspn(ed->name, "[");
            snprintf(buf, sizeof(buf), "%.*s::%s", (int)dl, ed->name, vd->name);
        }
        call_void1(lo, "__gt_puts", lower_str_lit(lo, buf));
        if (vd->nparams) {
            uint32_t off = 1;
            call_void1(lo, "__gt_puts", lower_str_lit(lo, "("));
            for (j = 0; j < vd->nparams; j++) {
                if (j) call_void1(lo, "__gt_puts", lower_str_lit(lo, ", "));
                print_value(lo, base + (int32_t)off, vd->ptypes[j]);
                off += ty_slots(lo, vd->ptypes[j]);
            }
            call_void1(lo, "__gt_puts", lower_str_lit(lo, ")"));
        }
        if (!lo->cur_term) emit_jmp_pending(lo, &end_pl);
        {
            uint32_t fail_b = mkblock(lo);
            plist_patch(lo, &fail_pl, fail_b);
            gb(lo, fail_b);
        }
    }
    /* 非法 tag（理论上不可达） */
    call_void1(lo, "__gt_puts", lower_str_lit(lo, "<invalid enum>"));
    emit_jmp_pending(lo, &end_pl);
    {
        uint32_t end_b = mkblock(lo);
        plist_patch(lo, &end_pl, end_b);
        gb(lo, end_b);
    }
}

/* put(tuple)：输出 `(v0, v1, ...)` */
static void print_value(Lo *lo, int32_t v, uint8_t ty);

static void print_tuple(Lo *lo, int32_t base, uint8_t ty) {
    TupleDef *td = tuple_def_of_ty(ty);
    uint32_t i, off = 0;
    if (!td) return;
    call_void1(lo, "__gt_puts", lower_str_lit(lo, "("));
    for (i = 0; i < td->n; i++) {
        if (i) call_void1(lo, "__gt_puts", lower_str_lit(lo, ", "));
        print_value(lo, base + (int32_t)off, td->etys[i]);
        off += ty_slots(lo, td->etys[i]);
    }
    call_void1(lo, "__gt_puts", lower_str_lit(lo, ")"));
}

/* 在索引 i != 0 时输出分隔符 ", " */
static void print_sep(Lo *lo, int32_t i) {
    int32_t z = new_vreg(lo);
    PList skip;
    uint32_t then_b, after_b;
    emit_move_imm(lo, z, 0);
    memset(&skip, 0, sizeof(skip));
    emit_cmp_jcc_pending(lo, i, z, GT_CC_E, &skip);
    then_b = mkblock(lo);
    gb(lo, then_b);
    call_void1(lo, "__gt_puts", lower_str_lit(lo, ", "));
    after_b = mkblock(lo);
    emit_jmp(lo, after_b);
    plist_patch(lo, &skip, after_b);
    gb(lo, after_b);
}

/* put(list/set)：输出 `[v0, v1, ...]` / `{v0, v1, ...}` */
static void print_seq(Lo *lo, int32_t h, uint8_t cty) {
    int is_set = is_set_ty(cty);
    const char *lenfn = is_set ? "__gt_set_len" : "__gt_list_len";
    const char *getfn = is_set ? "__gt_set_at" : "__gt_list_get";
    uint8_t et = cont_elem_ty(cty);
    int32_t n = call_rt1(lo, lenfn, h);
    int32_t i = new_vreg(lo);
    uint32_t cond_b, body_b, step_b, end_b;
    PList endp;
    memset(&endp, 0, sizeof(endp));
    emit_move_imm(lo, i, 0);
    call_void1(lo, "__gt_puts", lower_str_lit(lo, is_set ? "{" : "["));
    cond_b = mkblock(lo);
    body_b = mkblock(lo);
    emit_jmp(lo, cond_b);
    gb(lo, cond_b);
    {
        emit_cmp_jcc_pending(lo, i, n, GT_CC_GE, &endp);
    }
    gb(lo, body_b);
    print_sep(lo, i);
    print_value(lo, call_rt2(lo, getfn, h, i), et);
    step_b = mkblock(lo);
    end_b = mkblock(lo);
    if (!lo->cur_term) emit_jmp(lo, step_b);
    gb(lo, step_b);
    {
        int32_t one = new_vreg(lo);
        emit_move_imm(lo, one, 1);
        emit_bin(lo, GT_OP_ADD, i, i, one);
    }
    emit_jmp(lo, cond_b);
    gb(lo, end_b);
    plist_patch(lo, &endp, end_b);
    call_void1(lo, "__gt_puts", lower_str_lit(lo, is_set ? "}" : "]"));
}

/* put(map)：输出 `{k: v, ...}` */
static void print_map(Lo *lo, int32_t h, uint8_t cty) {
    uint8_t kt = map_key_ty(cty), vt = map_val_ty(cty);
    int32_t n = call_rt1(lo, "__gt_map_len", h);
    int32_t i = new_vreg(lo);
    uint32_t cond_b, body_b, step_b, end_b;
    PList endp;
    memset(&endp, 0, sizeof(endp));
    emit_move_imm(lo, i, 0);
    call_void1(lo, "__gt_puts", lower_str_lit(lo, "{"));
    cond_b = mkblock(lo);
    body_b = mkblock(lo);
    emit_jmp(lo, cond_b);
    gb(lo, cond_b);
    {
        emit_cmp_jcc_pending(lo, i, n, GT_CC_GE, &endp);
    }
    gb(lo, body_b);
    print_sep(lo, i);
    print_value(lo, call_rt2(lo, "__gt_map_key_at", h, i), kt);
    call_void1(lo, "__gt_puts", lower_str_lit(lo, ": "));
    print_value(lo, call_rt2(lo, "__gt_map_val_at", h, i), vt);
    step_b = mkblock(lo);
    end_b = mkblock(lo);
    if (!lo->cur_term) emit_jmp(lo, step_b);
    gb(lo, step_b);
    {
        int32_t one = new_vreg(lo);
        emit_move_imm(lo, one, 1);
        emit_bin(lo, GT_OP_ADD, i, i, one);
    }
    emit_jmp(lo, cond_b);
    gb(lo, end_b);
    plist_patch(lo, &endp, end_b);
    call_void1(lo, "__gt_puts", lower_str_lit(lo, "}"));
}

static void print_value(Lo *lo, int32_t v, uint8_t ty) {
    if (ty == ATY_STR) call_void1(lo, "__gt_puts", v);
    else if (ty == ATY_BOOL) print_bool(lo, v);
    else if (ty == ATY_F64) {
        g_used_floats = 1;
        call_void1(lo, "__gt_putf64", v);
    } else if (ty == ATY_F32) {
        g_used_floats = 1;
        call_void1(lo, "__gt_putf32", v);
    } else if (ty == ATY_DEC) {
        call_void1(lo, "__gt_putdec", v);
    } else if (is_list_ty(ty) || is_set_ty(ty)) print_seq(lo, v, ty);
    else if (is_map_ty(ty)) print_map(lo, v, ty);
    else if (is_closure_ty(ty)) call_void1(lo, "__gt_puts", lower_str_lit(lo, "<fn>"));
    else if (is_tuple_ty(ty)) print_tuple(lo, v, ty);
    else if (ATY_IS_STRUCT(ty)) print_struct(lo, v, ty);
    else if (ATY_IS_ENUM(ty)) print_enum(lo, v, ty);
    else call_void1(lo, "__gt_puti", v);
}

/* 模式测试：把“是否匹配”物化为 0/1 vreg，绑定在当前位置声明 */
static int32_t lower_pat_cond(Lo *lo, AstPattern *pat, int32_t base, uint8_t ty) {
    switch ((AstPatKind)pat->kind) {
    case AP_WILD:
        {
            int32_t r = new_vreg(lo);
            emit_move_imm(lo, r, 1);
            return r;
        }
    case AP_BIND: {
        Var *existing = lookup_var(lo, pat->u.bind.name);
        if (!existing) {
            declare_var(lo, pat->u.bind.name, base, ty, 0);
            {
                int32_t r = new_vreg(lo);
                emit_move_imm(lo, r, 1);
                return r;
            }
        }
        return lower_compare(lo, AB_EQ, base, existing->vreg);
    }
    case AP_LIT: {
        uint8_t lt = ATY_UNKNOWN;
        int32_t lv;
        lv = lower_expr(lo, pat->u.lit, &lt);
        if (lt == ATY_STR) return call_rt2(lo, "__gt_str_eq", base, lv);
        if (lt != ATY_UNKNOWN && ty != ATY_UNKNOWN && lt != ty) {
            int ok = 0;
            int32_t cv = coerce_num(lo, lv, lt, ty, &ok);
            if (ok) {
                lv = cv;
                lt = ty;
            } else {
                lerr(lo, pat->line, pat->col, "E202", "模式类型 %s 与主体类型 %s 不一致", ty_name(lo, lt),
                     ty_name(lo, ty));
            }
        }
        if (is_float_ty(ty)) return call_rt2(lo, float_cmp_sym(ty, AB_EQ), base, lv);
        return lower_compare(lo, AB_EQ, base, lv);
    }
    case AP_RANGE: {
        uint8_t lt = ATY_UNKNOWN, ht = ATY_UNKNOWN;
        int32_t lv = lower_expr(lo, pat->u.range.lo, &lt);
        int32_t hv = lower_expr(lo, pat->u.range.hi, &ht);
        int32_t ge_lo, lt_hi, r;
        if (is_float_ty(ty)) {
            int ok1 = 0, ok2 = 0;
            lv = coerce_num(lo, lv, lt, ty, &ok1);
            hv = coerce_num(lo, hv, ht, ty, &ok2);
            if (!ok1 || !ok2) lerr(lo, pat->line, pat->col, "E202", "浮点范围模式边界类型不匹配");
            ge_lo = call_rt2(lo, float_cmp_sym(ty, AB_GE), base, lv);
            lt_hi = call_rt2(lo, float_cmp_sym(ty, AB_LT), base, hv);
        } else {
            if (lt != ATY_I64 || ht != ATY_I64) {
                lerr(lo, pat->line, pat->col, "E201", "范围模式要求整数边界");
            }
            ge_lo = lower_compare(lo, AB_GE, base, lv);
            lt_hi = lower_compare(lo, AB_LT, base, hv);
        }
        r = new_vreg(lo);
        emit_bin(lo, GT_OP_AND, r, ge_lo, lt_hi);
        return r;
    }
    case AP_VARIANT: {
        EnumDef *ed = enum_def_of_ty(lo, ty);
        int vi;
        VariantDef *vd;
        uint32_t j;
        int32_t acc;
        if (!ed) {
            lerr(lo, pat->line, pat->col, "E203", "枚举模式要求枚举主体，实际是 %s", ty_name(lo, ty));
            acc = new_vreg(lo);
            emit_move_imm(lo, acc, 1);
            return acc;
        }
        if (pat->u.variant.ename && strcmp(ed->name, pat->u.variant.ename) != 0) {
            lerr(lo, pat->line, pat->col, "E202", "枚举模式 %s 与主体类型 %s 不一致", pat->u.variant.ename,
                 ed->name);
        }
        vi = enum_variant_index(ed, pat->u.variant.vname);
        if (vi < 0) {
            lerr(lo, pat->line, pat->col, "E102", "枚举 `%s` 没有变体 `%s`", ed->name, pat->u.variant.vname);
            acc = new_vreg(lo);
            emit_move_imm(lo, acc, 1);
            return acc;
        }
        vd = &ed->variants[vi];
        if (pat->u.variant.nargs != vd->nparams) {
            lerr(lo, pat->line, pat->col, "E601", "变体 `%s::%s` 需要 %u 个载荷模式，实际 %u 个", ed->name,
                 vd->name, (unsigned)vd->nparams, (unsigned)pat->u.variant.nargs);
        }
        {
            int32_t tag_v = new_vreg(lo);
            emit_move_imm(lo, tag_v, vi);
            acc = lower_compare(lo, AB_EQ, base, tag_v);
        }
        {
            uint32_t off = 1;
            for (j = 0; j < pat->u.variant.nargs && j < vd->nparams; j++) {
                int32_t sub = lower_pat_cond(lo, pat->u.variant.args[j], base + (int32_t)off, vd->ptypes[j]);
                int32_t t = new_vreg(lo);
                emit_bin(lo, GT_OP_AND, t, acc, sub);
                acc = t;
                off += ty_slots(lo, vd->ptypes[j]);
            }
        }
        return acc;
    }
    default:
        lerr(lo, pat->line, pat->col, "E002", "不支持的 match 模式");
        {
            int32_t r = new_vreg(lo);
            emit_move_imm(lo, r, 1);
            return r;
        }
    }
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
        if (at == ATY_VOID) continue;
        if (at == ATY_UNKNOWN) at = ATY_I64;
        if (at == ATY_I64 || at == ATY_STR || at == ATY_BOOL || at == ATY_F64 || at == ATY_F32 ||
            at == ATY_DEC || is_multi_ty(at) || is_list_ty(at) || is_set_ty(at) || is_map_ty(at)) {
            print_value(lo, v, at);
        } else {
            lerr(lo, e->u.call.args[i]->line, e->u.call.args[i]->col, "E405", "put/print 暂不支持该类型（%s）",
                 ty_name(lo, at));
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

static int32_t conv_error(Lo *lo, AstExpr *e, uint8_t *ty, const char *msg) {
    lerr(lo, e->line, e->col, "E405", "%s", msg);
    *ty = ATY_UNKNOWN;
    {
        int32_t d = new_vreg(lo);
        emit_move_imm(lo, d, 0);
        return d;
    }
}

static int32_t lower_conv(Lo *lo, AstExpr *e, uint8_t to, uint8_t *ty) {
    uint8_t at = ATY_UNKNOWN;
    int32_t v;
    if (e->u.call.nargs != 1) return conv_error(lo, e, ty, "数值转换函数需要且仅需要 1 个实参");
    v = lower_expr(lo, e->u.call.args[0], &at);
    if (to == ATY_DEC) {
        int ok = 0;
        int32_t cv = coerce_num(lo, v, at, ATY_DEC, &ok);
        if (!ok && at != ATY_DEC && at != ATY_UNKNOWN) {
            return conv_error(lo, e, ty, "decimal() 不支持该实参类型");
        }
        *ty = ATY_DEC;
        return cv;
    }
    if (to == ATY_STR) {
        if (at == ATY_STR) {
            *ty = ATY_STR;
            return v;
        }
        if (at == ATY_I64) v = call_rt1(lo, "__gt_int_str", v);
        else if (at == ATY_BOOL) v = call_rt1(lo, "__gt_bool_str", v);
        else if (at == ATY_F64) v = call_rt1(lo, "__gt_f64_str", v);
        else if (at == ATY_F32) v = call_rt1(lo, "__gt_f32_str", v);
        else if (at == ATY_DEC) v = call_rt1(lo, "__gt_dec_str", v);
        else if (at != ATY_UNKNOWN) return conv_error(lo, e, ty, "str() 不支持该实参类型");
        *ty = ATY_STR;
        return v;
    }
    if (to == ATY_I64) {
        if (at == ATY_STR) {
            v = call_rt1(lo, "__gt_str_int", v);
        } else if (at == ATY_F64) {
            g_used_floats = 1;
            v = call_rt1(lo, "__gt_f64_i", v);
        } else if (at == ATY_F32) {
            g_used_floats = 1;
            v = call_rt1(lo, "__gt_f32_i", v);
        } else if (at == ATY_DEC) {
            v = call_rt1(lo, "__gt_dec_i", v);
        } else if (at != ATY_I64 && at != ATY_BOOL && at != ATY_UNKNOWN) {
            return conv_error(lo, e, ty, "int() 不支持该实参类型");
        }
        *ty = ATY_I64;
        return v;
    }
    if (to == ATY_F64 || to == ATY_F32) {
        int ok = 0;
        if (at == ATY_STR) {
            v = call_rt1(lo, "__gt_str_f64", v);
            at = ATY_F64;
        }
        if (at != ATY_UNKNOWN) {
            g_used_floats = 1;
            v = coerce_num(lo, v, at, to, &ok);
            if (!ok && at != ATY_F32 && at != ATY_F64) {
                return conv_error(lo, e, ty, "f64()/f32() 不支持该实参类型");
            }
        }
        *ty = to;
        return v;
    }
    /* to == ATY_BOOL */
    if (at == ATY_F64) {
        g_used_floats = 1;
        v = call_rt1(lo, "__gt_f64_bool", v);
    } else if (at == ATY_F32) {
        g_used_floats = 1;
        v = call_rt1(lo, "__gt_f32_bool", v);
    } else if (at == ATY_I64) {
        int32_t z = new_vreg(lo);
        emit_move_imm(lo, z, 0);
        v = lower_compare(lo, AB_NE, v, z);
    } else if (at == ATY_STR) {
        v = call_rt1(lo, "__gt_str_bool", v);
    } else if (at != ATY_BOOL && at != ATY_UNKNOWN) {
        return conv_error(lo, e, ty, "bool() 不支持该实参类型");
    }
    *ty = ATY_BOOL;
    return v;
}

/* 容器元素类型检查/数值提升 */
static int32_t cont_coerce(Lo *lo, uint8_t cty, int32_t v, uint8_t vt, AstExpr *at) {
    uint8_t et = cont_elem_ty(cty);
    if (et != ATY_UNKNOWN && vt != ATY_UNKNOWN && et != vt) {
        int ok = 0;
        int32_t cv = coerce_num(lo, v, vt, et, &ok);
        if (ok) return cv;
        lerr(lo, at->line, at->col, "E202", "容器元素类型应为 %s，实际是 %s", ty_name(lo, et), ty_name(lo, vt));
    }
    return v;
}

/* 空容器（元素类型未知）在首次 push/insert 时细化变量类型 */
static void refine_cont(Lo *lo, AstExpr *carg, uint8_t cty, uint8_t vt, int kind) {
    Var *v;
    if (!carg || carg->kind != AX_IDENT || vt == ATY_UNKNOWN) return;
    if (cont_elem_ty(cty) != ATY_UNKNOWN) return;
    v = lookup_var(lo, carg->u.ident.name);
    if (!v) return;
    v->ty = ensure_agg_ty((uint8_t)kind, &vt, 1);
}

/* sum(list)：元素求和（int/f64/f32） */
static int32_t lower_sum(Lo *lo, AstExpr *e, uint8_t *ty) {
    uint8_t ct = ATY_UNKNOWN;
    uint8_t et;
    int32_t h, n, i_v, acc;
    uint32_t cond_b, body_b, step_b, end_b;
    PList endp;
    if (e->u.call.nargs != 1) {
        lerr(lo, e->line, e->col, "E601", "sum 需要 1 个实参");
        *ty = ATY_I64;
        return new_vreg(lo);
    }
    h = lower_expr(lo, e->u.call.args[0], &ct);
    if (!is_list_ty(ct)) {
        lerr(lo, e->line, e->col, "E203", "sum 只支持 list，实际是 %s", ty_name(lo, ct));
        *ty = ATY_I64;
        return new_vreg(lo);
    }
    et = cont_elem_ty(ct);
    if (et == ATY_UNKNOWN) et = ATY_I64;
    if (et == ATY_STR || et == ATY_BOOL || is_multi_ty(et)) {
        lerr(lo, e->line, e->col, "E203", "sum 不支持元素类型 %s", ty_name(lo, et));
        et = ATY_I64;
    }
    memset(&endp, 0, sizeof(endp));
    n = call_rt1(lo, "__gt_list_len", h);
    i_v = new_vreg(lo);
    emit_move_imm(lo, i_v, 0);
    acc = new_vreg(lo);
    if (is_float_ty(et)) g_used_floats = 1;
    emit_move_imm(lo, acc, 0);
    cond_b = mkblock(lo);
    body_b = mkblock(lo);
    emit_jmp(lo, cond_b);
    gb(lo, cond_b);
    {
        emit_cmp_jcc_pending(lo, i_v, n, GT_CC_GE, &endp);
    }
    gb(lo, body_b);
    {
        int32_t v = call_rt2(lo, "__gt_list_get", h, i_v);
        int32_t t;
        if (is_float_ty(et)) {
            t = call_rt2(lo, float_bin_sym(et, AB_ADD), acc, v);
        } else {
            t = new_vreg(lo);
            emit_bin(lo, GT_OP_ADD, t, acc, v);
        }
        emit_move(lo, acc, t);
    }
    step_b = mkblock(lo);
    end_b = mkblock(lo);
    if (!lo->cur_term) emit_jmp(lo, step_b);
    gb(lo, step_b);
    {
        int32_t one = new_vreg(lo);
        emit_move_imm(lo, one, 1);
        emit_bin(lo, GT_OP_ADD, i_v, i_v, one);
    }
    emit_jmp(lo, cond_b);
    gb(lo, end_b);
    plist_patch(lo, &endp, end_b);
    *ty = et;
    return acc;
}

/* 字符串内置的统一调用：ret 0=str 1=i64 2=list[str] */
static int32_t call_str_builtin(Lo *lo, AstExpr *e, uint8_t *ty, const char *sym, int nargs, int ret) {
    int32_t a[3];
    uint8_t t = ATY_UNKNOWN;
    int i;
    if ((int)e->u.call.nargs != nargs) {
        lerr(lo, e->line, e->col, "E601", "%s 需要 %d 个实参，实际 %u 个", sym, nargs,
             (unsigned)e->u.call.nargs);
        *ty = ATY_UNKNOWN;
        return new_vreg(lo);
    }
    for (i = 0; i < nargs; i++) a[i] = lower_expr(lo, e->u.call.args[i], &t);
    if (ret == 1) *ty = ATY_I64;
    else if (ret == 2) {
        uint8_t et = ATY_STR;
        *ty = ensure_agg_ty(1, &et, 1);
    } else {
        *ty = ATY_STR;
    }
    if (nargs == 0) return call_rt0(lo, sym);
    if (nargs == 1) return call_rt1(lo, sym, a[0]);
    if (nargs == 2) return call_rt2(lo, sym, a[0], a[1]);
    return call_rt3(lo, sym, a[0], a[1], a[2]);
}

/* 把结构体值装箱为 dyn 句柄：堆块 [对象块指针, impl 下标] */
static int32_t pack_agg(Lo *lo, int32_t v, uint8_t ty, uint32_t srcslots);
static int32_t box_dyn(Lo *lo, int32_t v, uint8_t srcty, uint8_t dyn_ty, uint16_t line, uint16_t col) {
    int ti = dyn_trait_idx(dyn_ty);
    int implid = -1;
    uint32_t i;
    int32_t obj, sz, buf, imp;
    GtOperand st[2];
    if (!ATY_IS_STRUCT(srcty)) {
        lerr(lo, line, col, "E203", "dyn 装箱要求结构体，实际是 %s", ty_name(lo, srcty));
        return v;
    }
    for (i = 0; i < g_nimpls; i++) {
        if (g_impls[i].trait == ti && g_impls[i].struct_idx == (int)(srcty - ATY_STRUCT_BASE)) {
            implid = (int)i;
            break;
        }
    }
    if (implid < 0) {
        lerr(lo, line, col, "E203", "类型 %s 没有实现 trait `%s`",
             ty_name(lo, srcty), ti >= 0 ? g_traits[ti].name : "?");
        return v;
    }
    obj = pack_agg(lo, v, srcty, ty_slots(lo, srcty));
    sz = new_vreg(lo);
    emit_move_imm(lo, sz, 16);
    buf = call_rt1(lo, "gt_alloc", sz);
    st[0] = gt_op_mem(buf, -1, 1, 0, 8);
    st[1] = gt_op_vreg(obj, 8);
    emit(lo, GT_OP_STORE, st, 2);
    imp = new_vreg(lo);
    emit_move_imm(lo, imp, implid);
    st[0] = gt_op_mem(buf, -1, 1, 8, 8);
    st[1] = gt_op_vreg(imp, 8);
    emit(lo, GT_OP_STORE, st, 2);
    return buf;
}

/* 聚合实参打包：槽位写入堆块，传块指针（与形参侧解包约定配对） */
static int32_t pack_agg(Lo *lo, int32_t v, uint8_t ty, uint32_t srcslots) {
    uint32_t slots = ty_slots(lo, ty), k;
    int32_t nbytes = new_vreg(lo);
    int32_t buf;
    emit_move_imm(lo, nbytes, (int64_t)slots * 8);
    buf = call_rt1(lo, "gt_alloc", nbytes);
    for (k = 0; k < slots; k++) {
        GtOperand st[2];
        st[0] = gt_op_mem(buf, -1, 1, (int32_t)(k * 8), 8);
        if (k < srcslots) st[1] = gt_op_vreg(v + (int32_t)k, 8);
        else st[1] = gt_op_imm(0, 8);
        emit(lo, GT_OP_STORE, st, 2);
    }
    return buf;
}

/* 通用用户函数调用：pre 为已求值的实参前缀（方法调用的 self） */
/* 已求值实参的用户函数调用（方法调用/运算符重载共用） */
static int32_t emit_call_ready(Lo *lo, FnSig *sig, int32_t *vals, uint8_t *tys, uint32_t total, uint8_t *ty,
                               uint16_t line, uint16_t col) {
    GtOperand ops[8];
    uint32_t i;
    int32_t dst;
    if (total != sig->nparams) {
        lerr(lo, line, col, "E601", "函数 `%s` 需要 %u 个参数，实际 %u 个", sig->name, (unsigned)sig->nparams,
             (unsigned)total);
    }
    if (total > 7) {
        lerr(lo, line, col, "E601", "当前后端最多支持 7 个实参");
        *ty = ATY_UNKNOWN;
        dst = new_vreg(lo);
        emit_move_imm(lo, dst, 0);
        return dst;
    }
    dst = new_vreg(lo);
    ops[0] = gt_op_vreg(dst, 8);
    ops[1] = gt_op_sym(gt_func_intern(lo->f, sig->name), 8);
    for (i = 0; i < total && i < 7; i++) {
        uint8_t want = i < sig->nparams ? sig->ptypes[i] : ATY_UNKNOWN;
        int32_t v = vals[i];
        if (is_dyn_ty(want) && ATY_IS_STRUCT(tys[i])) {
            v = box_dyn(lo, v, tys[i], want, line, col);
        } else if (is_multi_ty(want)) {
            if (tys[i] != ATY_UNKNOWN && tys[i] != want && !enum_family_compat(lo, want, tys[i])) {
                lerr(lo, line, col, "E602", "参数 %u 期望 %s，实际 %s", (unsigned)(i + 1), ty_name(lo, want),
                     ty_name(lo, tys[i]));
            }
            v = pack_agg(lo, v, want, tys[i] != ATY_UNKNOWN ? ty_slots(lo, tys[i]) : ty_slots(lo, want));
        } else if (want != ATY_UNKNOWN && tys[i] != ATY_UNKNOWN && tys[i] != want &&
                   !closure_compat(want, tys[i]) && !enum_family_compat(lo, want, tys[i])) {
            int ok = 0;
            int32_t cv = coerce_num(lo, v, tys[i], want, &ok);
            if (ok) {
                v = cv;
            } else {
                lerr(lo, line, col, "E602", "参数 %u 期望 %s，实际 %s", (unsigned)(i + 1), ty_name(lo, want),
                     ty_name(lo, tys[i]));
            }
        }
        ops[2 + i] = gt_op_vreg(v, 8);
    }
    emit(lo, GT_OP_SAFEPOINT, NULL, 0);
    emit(lo, GT_OP_CALL, ops, 2 + total);
    *ty = sig->ret;
    if (is_multi_ty(sig->ret)) {
        uint32_t slots = ty_slots(lo, sig->ret), k;
        int32_t base = alloc_fields(lo, slots);
        for (k = 0; k < slots; k++) {
            GtOperand ld[2];
            ld[0] = gt_op_vreg(base + (int32_t)k, 8);
            ld[1] = gt_op_mem(dst, -1, 1, (int32_t)(k * 8), 8);
            emit(lo, GT_OP_LOAD, ld, 2);
        }
        return base;
    }
    return dst;
}

static int32_t emit_call_sig(Lo *lo, FnSig *sig, AstExpr *e, int32_t *pre_v, uint8_t *pre_t,
                             uint32_t npre, uint8_t *ty) {
    int32_t vals[8];
    uint8_t tys[8];
    uint32_t i, total = npre + e->u.call.nargs;
    for (i = 0; i < npre; i++) {
        vals[i] = pre_v[i];
        tys[i] = pre_t[i];
    }
    for (i = 0; i < e->u.call.nargs; i++) {
        tys[npre + i] = ATY_UNKNOWN;
        vals[npre + i] = lower_expr(lo, e->u.call.args[i], &tys[npre + i]);
    }
    return emit_call_ready(lo, sig, vals, tys, total, ty, e->line, e->col);
}

/* 间接调用：h 为闭包句柄（slot0=函数指针） */
static int32_t emit_indirect(Lo *lo, AstExpr *e, int32_t h, uint8_t ct, uint8_t *ty) {
    uint32_t i, nargs = e->u.call.nargs;
    GtOperand ops[8];
    int32_t fnp, dst;
    if (!is_closure_ty(ct) && ct != ATY_UNKNOWN) {
        lerr(lo, e->line, e->col, "E603", "调用目标不是函数值（%s）", ty_name(lo, ct));
    }
    if (nargs > 4) {
        lerr(lo, e->line, e->col, "E601", "间接调用最多支持 4 个实参");
        nargs = 4;
    }
    fnp = new_vreg(lo);
    {
        GtOperand ld[2];
        ld[0] = gt_op_vreg(fnp, 8);
        ld[1] = gt_op_mem(h, -1, 1, 0, 8);
        emit(lo, GT_OP_LOAD, ld, 2);
    }
    dst = new_vreg(lo);
    ops[0] = gt_op_vreg(dst, 8);
    ops[1] = gt_op_vreg(fnp, 8);
    for (i = 0; i < nargs; i++) {
        uint8_t at = ATY_UNKNOWN;
        int32_t v = lower_expr(lo, e->u.call.args[i], &at);
        ops[2 + i] = gt_op_vreg(v, 8);
    }
    /* env 作为最后一个实参：命名函数多收一个实参在 ABI 上无害 */
    ops[2 + nargs] = gt_op_vreg(h, 8);
    emit(lo, GT_OP_SAFEPOINT, NULL, 0);
    emit(lo, GT_OP_CALLI, ops, 3 + nargs);
    *ty = closure_ret_ty(ct);
    return dst;
}

static int32_t lower_indirect(Lo *lo, AstExpr *e, uint8_t *ty) {
    uint8_t ct = ATY_UNKNOWN;
    int32_t h = lower_expr(lo, e->u.call.callee, &ct);
    return emit_indirect(lo, e, h, ct, ty);
}

static bool is_std_module(const char *n) {
    static const char *mods[] = {"math",  "string", "file", "os",   "json",   "toml", "net",
                                "http",  "web",    "sql",  "rand", "random", "crypto", "entropy",
                                "session", "core", "ast",  "sys",  "io",     "time", "decimal"};
    size_t i;
    if (!n) return false;
    for (i = 0; i < sizeof(mods) / sizeof(mods[0]); i++) {
        if (strcmp(n, mods[i]) == 0) return true;
    }
    return false;
}

/* dyn 方法调用：按 impl 下标分支，解包对象后调用具体类型的方法 */
static int32_t lower_dyn_method(Lo *lo, AstExpr *e, int32_t h, uint8_t dt, uint8_t *ty) {
    int ti = dyn_trait_idx(dt);
    const char *mname = e->u.call.callee->u.field.name;
    int32_t obj = new_vreg(lo), imp = new_vreg(lo), out = new_vreg(lo);
    uint32_t i, k, nargs = e->u.call.nargs;
    int32_t avals[6];
    uint8_t atys[6];
    PList end_pl;
    uint8_t ret_ty = ATY_UNKNOWN;
    int found = 0;
    GtOperand ld[2];
    emit_move_imm(lo, out, 0);
    ld[0] = gt_op_vreg(obj, 8);
    ld[1] = gt_op_mem(h, -1, 1, 0, 8);
    emit(lo, GT_OP_LOAD, ld, 2);
    ld[0] = gt_op_vreg(imp, 8);
    ld[1] = gt_op_mem(h, -1, 1, 8, 8);
    emit(lo, GT_OP_LOAD, ld, 2);
    if (nargs > 6) {
        lerr(lo, e->line, e->col, "E601", "dyn 方法最多支持 6 个实参");
        nargs = 6;
    }
    for (i = 0; i < nargs; i++) {
        atys[i] = ATY_UNKNOWN;
        avals[i] = lower_expr(lo, e->u.call.args[i], &atys[i]);
    }
    memset(&end_pl, 0, sizeof(end_pl));
    for (i = 0; i < g_nimpls; i++) {
        StructDef *sd;
        char qname[256];
        FnSig *msig;
        int32_t cmpv, cond;
        PList next_pl;
        uint32_t then_b;
        if (g_impls[i].trait != ti) continue;
        sd = &lo->structs[g_impls[i].struct_idx];
        snprintf(qname, sizeof(qname), "%s.%s", sd->name, mname);
        msig = find_sig(lo, qname);
        if (!msig) {
            lerr(lo, e->line, e->col, "E102", "类型 `%s` 未实现方法 `%s`", sd->name, mname);
            continue;
        }
        if (msig->nparams != nargs + 1) {
            lerr(lo, e->line, e->col, "E601", "方法 `%s` 需要 %u 个实参", qname, (unsigned)(msig->nparams - 1));
            continue;
        }
        found = 1;
        cmpv = new_vreg(lo);
        emit_move_imm(lo, cmpv, (int64_t)i);
        cond = lower_compare(lo, AB_EQ, imp, cmpv);
        memset(&next_pl, 0, sizeof(next_pl));
        then_b = mkblock(lo);
        emit_jcc_pending(lo, GT_CC_E, cond, &next_pl);
        gb(lo, then_b);
        {
            uint8_t sty = (uint8_t)(ATY_STRUCT_BASE + g_impls[i].struct_idx);
            uint32_t sslots = ty_slots(lo, sty);
            int32_t base = alloc_fields(lo, sslots);
            int32_t vals[8];
            uint8_t tys[8];
            uint32_t t;
            uint8_t rty = ATY_UNKNOWN;
            int32_t rv;
            for (k = 0; k < sslots; k++) {
                ld[0] = gt_op_vreg(base + (int32_t)k, 8);
                ld[1] = gt_op_mem(obj, -1, 1, (int32_t)(k * 8), 8);
                emit(lo, GT_OP_LOAD, ld, 2);
            }
            vals[0] = base;
            tys[0] = sty;
            for (t = 0; t < nargs; t++) {
                vals[t + 1] = avals[t];
                tys[t + 1] = atys[t];
            }
            rv = emit_call_ready(lo, msig, vals, tys, nargs + 1, &rty, e->line, e->col);
            if (is_multi_ty(rty)) {
                lerr(lo, e->line, e->col, "E603", "dyn 方法暂不支持聚合返回值");
            } else {
                emit_move(lo, out, rv);
            }
            ret_ty = rty;
        }
        emit_jmp_pending(lo, &end_pl);
        {
            uint32_t nb = mkblock(lo);
            plist_patch(lo, &next_pl, nb);
            gb(lo, nb);
        }
    }
    if (!found) {
        lerr(lo, e->line, e->col, "E102", "trait `%s` 没有方法 `%s` 的可调用实现", ti >= 0 ? g_traits[ti].name : "?",
             mname);
    }
    if (!lo->cur_term) emit_jmp_pending(lo, &end_pl);
    {
        uint32_t end_b = mkblock(lo);
        plist_patch(lo, &end_pl, end_b);
        gb(lo, end_b);
    }
    *ty = ret_ty;
    return out;
}

static int32_t lower_call(Lo *lo, AstExpr *e, uint8_t *ty) {
    FnSig *sig;
    uint32_t i, nargs = e->u.call.nargs;
    int32_t dst;
    GtOperand ops[8];
    /* 标准库模块限定调用 math.sqrt(...) / string.reverse(...)：按内建名分发 */
    if (e->u.call.callee->kind == AX_FIELD) {
        AstExpr *fe = e->u.call.callee;
        if (fe->u.field.base->kind == AX_IDENT && is_std_module(fe->u.field.base->u.ident.name) &&
            !lookup_var(lo, fe->u.field.base->u.ident.name)) {
            AstExpr tmp = *e;
            AstExpr id;
            memset(&id, 0, sizeof(id));
            id.kind = AX_IDENT;
            id.line = fe->line;
            id.col = fe->col;
            id.u.ident.name = fe->u.field.name;
            tmp.u.call.callee = &id;
            return lower_call(lo, &tmp, ty);
        }
    }
    if (e->u.call.callee->kind == AX_IDENT) {
        const char *nm = e->u.call.callee->u.ident.name;
        if (strcmp(nm, "put") == 0) return lower_print(lo, e, 1, ty);
        if (strcmp(nm, "print") == 0) return lower_print(lo, e, 0, ty);
        if (strcmp(nm, "int") == 0 || strcmp(nm, "i64") == 0) return lower_conv(lo, e, ATY_I64, ty);
        if (strcmp(nm, "f64") == 0 || strcmp(nm, "float") == 0 || strcmp(nm, "double") == 0)
            return lower_conv(lo, e, ATY_F64, ty);
        if (strcmp(nm, "f32") == 0) return lower_conv(lo, e, ATY_F32, ty);
        if (strcmp(nm, "bool") == 0) return lower_conv(lo, e, ATY_BOOL, ty);
        if (strcmp(nm, "decimal") == 0 || strcmp(nm, "dec") == 0) return lower_conv(lo, e, ATY_DEC, ty);
        if (strcmp(nm, "str") == 0 || strcmp(nm, "string") == 0) return lower_conv(lo, e, ATY_STR, ty);
        /* 裸机内建：端口 IO（outb/inb）与 CPU 控制（cli/sti/hlt），仅 *-none 目标可用 */
        if (strcmp(nm, "outb") == 0 || strcmp(nm, "inb") == 0 || strcmp(nm, "cli") == 0 ||
            strcmp(nm, "sti") == 0 || strcmp(nm, "hlt") == 0) {
            if (!g_bare_target)
                return conv_error(lo, e, ty, "outb/inb/cli/sti/hlt 仅在裸机目标（x86_64-none / i686-none）可用");
            if (strcmp(nm, "outb") == 0) {
                uint8_t at = ATY_UNKNOWN;
                int32_t port, val;
                if (nargs != 2) return conv_error(lo, e, ty, "outb 需要 2 个实参（port, value）");
                port = lower_expr(lo, e->u.call.args[0], &at);
                val = lower_expr(lo, e->u.call.args[1], &at);
                call_rt2(lo, "__gt_outb", port, val);
                *ty = ATY_VOID;
                return 0;
            }
            if (strcmp(nm, "inb") == 0) {
                uint8_t at = ATY_UNKNOWN;
                int32_t port;
                if (nargs != 1) return conv_error(lo, e, ty, "inb 需要 1 个实参（port）");
                port = lower_expr(lo, e->u.call.args[0], &at);
                *ty = ATY_I64;
                return call_rt1(lo, "__gt_inb", port);
            }
            if (nargs != 0) return conv_error(lo, e, ty, "cli/sti/hlt 不需要实参");
            call_rt0(lo, strcmp(nm, "cli") == 0 ? "__gt_cli" : strcmp(nm, "sti") == 0 ? "__gt_sti" : "__gt_hlt");
            *ty = ATY_VOID;
            return 0;
        }
        if (strcmp(nm, "len") == 0) {
            uint8_t at = ATY_UNKNOWN;
            int32_t v;
            if (nargs != 1) return conv_error(lo, e, ty, "len 需要且仅需要 1 个实参");
            v = lower_expr(lo, e->u.call.args[0], &at);
            *ty = ATY_I64;
            if (at == ATY_STR) return call_rt1(lo, "__gt_str_len", v);
            if (is_list_ty(at)) return call_rt1(lo, "__gt_list_len", v);
            if (is_set_ty(at)) return call_rt1(lo, "__gt_set_len", v);
            if (is_map_ty(at)) return call_rt1(lo, "__gt_map_len", v);
            return conv_error(lo, e, ty, "len 只支持 str/list/set/map");
        }
        if (strcmp(nm, "list") == 0 || strcmp(nm, "List") == 0) {
            uint8_t et = ATY_UNKNOWN;
            *ty = ensure_agg_ty(1, &et, 1);
            return call_rt0(lo, "__gt_list_new");
        }
        if (strcmp(nm, "set") == 0 || strcmp(nm, "Set") == 0) {
            uint8_t et = ATY_UNKNOWN;
            *ty = ensure_agg_ty(2, &et, 1);
            return call_rt0(lo, "__gt_set_new");
        }
        if (strcmp(nm, "map") == 0 || strcmp(nm, "dict") == 0 || strcmp(nm, "Map") == 0) {
            uint8_t et[2];
            et[0] = et[1] = ATY_UNKNOWN;
            *ty = ensure_agg_ty(3, et, 2);
            return call_rt0(lo, "__gt_map_new");
        }
        if (strcmp(nm, "range") == 0) {
            uint8_t t = ATY_UNKNOWN;
            uint8_t et = ATY_I64;
            int32_t a, b;
            if (nargs == 1) {
                a = lower_expr(lo, e->u.call.args[0], &t);
                *ty = ensure_agg_ty(1, &et, 1);
                return call_rt1(lo, "__gt_range", a);
            }
            if (nargs == 2) {
                a = lower_expr(lo, e->u.call.args[0], &t);
                b = lower_expr(lo, e->u.call.args[1], &t);
                *ty = ensure_agg_ty(1, &et, 1);
                return call_rt2(lo, "__gt_range2", a, b);
            }
            return conv_error(lo, e, ty, "range 需要 1 或 2 个实参");
        }
        if (strcmp(nm, "sum") == 0) return lower_sum(lo, e, ty);
        if (strcmp(nm, "Some") == 0 || strcmp(nm, "Ok") == 0 || strcmp(nm, "Err") == 0) {
            int is_some = strcmp(nm, "Some") == 0;
            const char *ename = is_some ? "Option" : "Result";
            int ei;
            int32_t base;
            uint8_t at = ATY_UNKNOWN;
            int32_t v;
            uint32_t slots;
            if (nargs != 1) return conv_error(lo, e, ty, "构造器需要 1 个实参");
            v = lower_expr(lo, e->u.call.args[0], &at);
            ei = is_some ? ensure_option_ty(lo, at) : find_enum_idx(lo, ename);
            if (ei < 0) return conv_error(lo, e, ty, "内建 Option/Result 未安装");
            {
                int vi = strcmp(nm, "Err") == 0 ? 1 : 0;
                VariantDef *vd = &lo->enums[ei].variants[vi];
                uint32_t need = ty_slots(lo, at == ATY_UNKNOWN ? ATY_I64 : at);
                if (vd->nparams > 0 && vd->ptypes[0] == ATY_UNKNOWN && at != ATY_UNKNOWN) {
                    vd->ptypes[0] = at;
                }
                if (need > vd->pslots) vd->pslots = need;
                if (vd->pslots > lo->enums[ei].max_payload) lo->enums[ei].max_payload = vd->pslots;
            }
            slots = 1 + lo->enums[ei].max_payload;
            base = alloc_fields(lo, slots);
            {
                uint32_t k;
                uint32_t n = ty_slots(lo, at == ATY_UNKNOWN ? ATY_I64 : at);
                emit_move_imm(lo, base, strcmp(nm, "Err") == 0 ? 1 : 0);
                for (k = 1; k < slots; k++) emit_move_imm(lo, base + (int32_t)k, 0);
                for (k = 0; k < n && 1 + (int32_t)k < base + (int32_t)slots; k++)
                    emit_move(lo, base + 1 + (int32_t)k, v + (int32_t)k);
            }
            *ty = (uint8_t)(ATY_ENUM_BASE + ei);
            return base;
        }
        if (strcmp(nm, "chan") == 0) {
            uint8_t et = ATY_UNKNOWN;
            *ty = ensure_agg_ty(1, &et, 1);
            return call_rt0(lo, "__gt_list_new");
        }
        if (strcmp(nm, "chan_send") == 0 || strcmp(nm, "send") == 0) {
            uint8_t ct = ATY_UNKNOWN, vt = ATY_UNKNOWN;
            int32_t h, v;
            if (nargs != 2) return conv_error(lo, e, ty, "chan_send 需要 2 个实参");
            h = lower_expr(lo, e->u.call.args[0], &ct);
            v = lower_expr(lo, e->u.call.args[1], &vt);
            call_rt2(lo, "__gt_list_push", h, v);
            *ty = ATY_VOID;
            {
                int32_t d = new_vreg(lo);
                emit_move_imm(lo, d, 0);
                return d;
            }
        }
        if (strcmp(nm, "chan_recv") == 0 || strcmp(nm, "recv") == 0) {
            uint8_t ct = ATY_UNKNOWN;
            int32_t h;
            if (nargs != 1) return conv_error(lo, e, ty, "chan_recv 需要 1 个实参");
            h = lower_expr(lo, e->u.call.args[0], &ct);
            *ty = ATY_UNKNOWN;
            return call_rt1(lo, "__gt_list_pop", h);
        }
        if (strcmp(nm, "chan_close") == 0) {
            if (nargs != 1) return conv_error(lo, e, ty, "chan_close 需要 1 个实参");
            {
                uint8_t t = ATY_UNKNOWN;
                lower_expr(lo, e->u.call.args[0], &t);
            }
            *ty = ATY_VOID;
            {
                int32_t d = new_vreg(lo);
                emit_move_imm(lo, d, 0);
                return d;
            }
        }
        if (strcmp(nm, "sleep") == 0) {
            uint8_t t = ATY_UNKNOWN;
            if (nargs != 1) return conv_error(lo, e, ty, "sleep 需要 1 个实参");
            lower_expr(lo, e->u.call.args[0], &t);
            *ty = ATY_VOID;
            {
                int32_t d = new_vreg(lo);
                emit_move_imm(lo, d, 0);
                return d;
            }
        }
        if (strcmp(nm, "sqrt") == 0 || strcmp(nm, "floor") == 0 || strcmp(nm, "ceil") == 0 ||
            strcmp(nm, "round") == 0 || strcmp(nm, "trunc") == 0 || strcmp(nm, "sin") == 0 ||
            strcmp(nm, "cos") == 0 || strcmp(nm, "tan") == 0 || strcmp(nm, "exp") == 0 ||
            strcmp(nm, "log") == 0 || strcmp(nm, "fabs") == 0 || strcmp(nm, "asin") == 0 ||
            strcmp(nm, "acos") == 0 || strcmp(nm, "atan") == 0 || strcmp(nm, "log2") == 0 ||
            strcmp(nm, "log10") == 0 || strcmp(nm, "cbrt") == 0) {
            const char *sym;
            uint8_t t = ATY_UNKNOWN;
            int32_t v;
            if (nargs != 1) return conv_error(lo, e, ty, "数学函数需要 1 个实参");
            v = lower_expr(lo, e->u.call.args[0], &t);
            {
                int ok = 0;
                g_used_floats = 1;
                v = coerce_num(lo, v, t, ATY_F64, &ok);
            }
            if (strcmp(nm, "sqrt") == 0) sym = "__gt_sqrt";
            else if (strcmp(nm, "floor") == 0) sym = "__gt_floor";
            else if (strcmp(nm, "ceil") == 0) sym = "__gt_ceil";
            else if (strcmp(nm, "round") == 0) sym = "__gt_round";
            else if (strcmp(nm, "trunc") == 0) sym = "__gt_trunc";
            else if (strcmp(nm, "sin") == 0) sym = "__gt_sin";
            else if (strcmp(nm, "cos") == 0) sym = "__gt_cos";
            else if (strcmp(nm, "tan") == 0) sym = "__gt_tan";
            else if (strcmp(nm, "exp") == 0) sym = "__gt_exp";
            else if (strcmp(nm, "log") == 0) sym = "__gt_log";
            else if (strcmp(nm, "asin") == 0) sym = "__gt_asin";
            else if (strcmp(nm, "acos") == 0) sym = "__gt_acos";
            else if (strcmp(nm, "atan") == 0) sym = "__gt_atan";
            else if (strcmp(nm, "log2") == 0) sym = "__gt_log2";
            else if (strcmp(nm, "log10") == 0) sym = "__gt_log10";
            else if (strcmp(nm, "cbrt") == 0) sym = "__gt_cbrt";
            else sym = "__gt_f64_abs";
            *ty = ATY_F64;
            return call_rt1(lo, sym, v);
        }
        if (strcmp(nm, "atan2") == 0 || strcmp(nm, "fmod") == 0 || strcmp(nm, "hypot") == 0) {
            uint8_t t1 = ATY_UNKNOWN, t2 = ATY_UNKNOWN;
            int32_t a, b;
            int ok1 = 0, ok2 = 0;
            const char *sym = strcmp(nm, "atan2") == 0 ? "__gt_atan2"
                              : (strcmp(nm, "fmod") == 0 ? "__gt_fmod" : "__gt_hypot");
            if (nargs != 2) return conv_error(lo, e, ty, "该数学函数需要 2 个实参");
            a = lower_expr(lo, e->u.call.args[0], &t1);
            b = lower_expr(lo, e->u.call.args[1], &t2);
            g_used_floats = 1;
            a = coerce_num(lo, a, t1, ATY_F64, &ok1);
            b = coerce_num(lo, b, t2, ATY_F64, &ok2);
            *ty = ATY_F64;
            return call_rt2(lo, sym, a, b);
        }
        if (strcmp(nm, "gcd") == 0 || strcmp(nm, "lcm") == 0 || strcmp(nm, "ipow") == 0 ||
            strcmp(nm, "comb") == 0) {
            uint8_t t1 = ATY_UNKNOWN, t2 = ATY_UNKNOWN;
            int32_t a, b;
            const char *sym;
            if (nargs != 2) return conv_error(lo, e, ty, "该数学函数需要 2 个实参");
            a = lower_expr(lo, e->u.call.args[0], &t1);
            b = lower_expr(lo, e->u.call.args[1], &t2);
            if (strcmp(nm, "gcd") == 0) sym = "__gt_gcd";
            else if (strcmp(nm, "lcm") == 0) sym = "__gt_lcm";
            else if (strcmp(nm, "ipow") == 0) sym = "__gt_ipow";
            else sym = "__gt_comb";
            *ty = ATY_I64;
            return call_rt2(lo, sym, a, b);
        }
        if (strcmp(nm, "isqrt") == 0) {
            uint8_t t = ATY_UNKNOWN;
            int32_t v;
            if (nargs != 1) return conv_error(lo, e, ty, "isqrt 需要 1 个实参");
            v = lower_expr(lo, e->u.call.args[0], &t);
            *ty = ATY_I64;
            return call_rt1(lo, "__gt_isqrt", v);
        }
        if (strcmp(nm, "powmod") == 0) {
            uint8_t t1 = ATY_UNKNOWN, t2 = ATY_UNKNOWN, t3 = ATY_UNKNOWN;
            int32_t a, b, c;
            if (nargs != 3) return conv_error(lo, e, ty, "powmod 需要 3 个实参");
            a = lower_expr(lo, e->u.call.args[0], &t1);
            b = lower_expr(lo, e->u.call.args[1], &t2);
            c = lower_expr(lo, e->u.call.args[2], &t3);
            *ty = ATY_I64;
            return call_rt3(lo, "__gt_powmod", a, b, c);
        }
        if (strcmp(nm, "factorial") == 0 || strcmp(nm, "fib") == 0 || strcmp(nm, "isprime") == 0) {
            uint8_t t = ATY_UNKNOWN;
            int32_t v;
            const char *sym = strcmp(nm, "factorial") == 0 ? "__gt_factorial"
                              : (strcmp(nm, "fib") == 0 ? "__gt_fib" : "__gt_isprime");
            if (nargs != 1) return conv_error(lo, e, ty, "该数学函数需要 1 个实参");
            v = lower_expr(lo, e->u.call.args[0], &t);
            *ty = strcmp(nm, "isprime") == 0 ? ATY_BOOL : ATY_I64;
            return call_rt1(lo, sym, v);
        }
        if (strcmp(nm, "pow") == 0) {
            uint8_t t1 = ATY_UNKNOWN, t2 = ATY_UNKNOWN;
            int32_t a, b;
            int ok1 = 0, ok2 = 0;
            if (nargs != 2) return conv_error(lo, e, ty, "pow 需要 2 个实参");
            a = lower_expr(lo, e->u.call.args[0], &t1);
            b = lower_expr(lo, e->u.call.args[1], &t2);
            g_used_floats = 1;
            a = coerce_num(lo, a, t1, ATY_F64, &ok1);
            b = coerce_num(lo, b, t2, ATY_F64, &ok2);
            *ty = ATY_F64;
            return call_rt2(lo, "__gt_pow", a, b);
        }
        if (strcmp(nm, "pi") == 0 || strcmp(nm, "e") == 0) {
            if (nargs != 0) return conv_error(lo, e, ty, "该常量函数不需要实参");
            g_used_floats = 1;
            *ty = ATY_F64;
            return call_rt0(lo, strcmp(nm, "pi") == 0 ? "__gt_pi" : "__gt_e");
        }
        if (strcmp(nm, "abs") == 0) {
            uint8_t t = ATY_UNKNOWN;
            int32_t v;
            if (nargs != 1) return conv_error(lo, e, ty, "abs 需要 1 个实参");
            v = lower_expr(lo, e->u.call.args[0], &t);
            *ty = t == ATY_UNKNOWN ? ATY_I64 : t;
            if (t == ATY_F64) {
                g_used_floats = 1;
                return call_rt1(lo, "__gt_f64_abs", v);
            }
            if (t == ATY_F32) {
                g_used_floats = 1;
                return call_rt1(lo, "__gt_f32_abs", v);
            }
            return call_rt1(lo, "__gt_iabs", v);
        }
        if (strcmp(nm, "min") == 0 || strcmp(nm, "max") == 0) {
            uint8_t t1 = ATY_UNKNOWN, t2 = ATY_UNKNOWN;
            int32_t a, b;
            const char *sym;
            if (nargs != 2) return conv_error(lo, e, ty, "min/max 需要 2 个实参");
            a = lower_expr(lo, e->u.call.args[0], &t1);
            b = lower_expr(lo, e->u.call.args[1], &t2);
            if (is_float_ty(t1) || is_float_ty(t2)) {
                uint8_t ct = is_float_ty(t1) ? t1 : t2;
                int ok1 = 0, ok2 = 0;
                g_used_floats = 1;
                a = coerce_num(lo, a, t1, ct, &ok1);
                b = coerce_num(lo, b, t2, ct, &ok2);
                *ty = ct;
                if (ct == ATY_F32) sym = strcmp(nm, "min") == 0 ? "__gt_f32_min" : "__gt_f32_max";
                else sym = strcmp(nm, "min") == 0 ? "__gt_f64_min" : "__gt_f64_max";
            } else {
                *ty = t1 == ATY_UNKNOWN ? ATY_I64 : t1;
                sym = strcmp(nm, "min") == 0 ? "__gt_min2" : "__gt_max2";
            }
            return call_rt2(lo, sym, a, b);
        }
        if (strcmp(nm, "substr") == 0) return call_str_builtin(lo, e, ty, "__gt_substr", 3, 0);
        if (strcmp(nm, "split") == 0) return call_str_builtin(lo, e, ty, "__gt_split", 2, 2);
        if (strcmp(nm, "join") == 0) return call_str_builtin(lo, e, ty, "__gt_join", 2, 0);
        if (strcmp(nm, "find") == 0) return call_str_builtin(lo, e, ty, "__gt_find", 2, 1);
        if (strcmp(nm, "upper") == 0) return call_str_builtin(lo, e, ty, "__gt_upper", 1, 0);
        if (strcmp(nm, "lower") == 0) return call_str_builtin(lo, e, ty, "__gt_lower", 1, 0);
        if (strcmp(nm, "trim") == 0) return call_str_builtin(lo, e, ty, "__gt_trim", 1, 0);
        if (strcmp(nm, "repeat") == 0) return call_str_builtin(lo, e, ty, "__gt_repeat", 2, 0);
        if (strcmp(nm, "replace") == 0) return call_str_builtin(lo, e, ty, "__gt_replace", 3, 0);
        if (strcmp(nm, "fmt_int") == 0) return call_str_builtin(lo, e, ty, "__gt_fmt_int", 2, 0);
        if (strcmp(nm, "pad_left") == 0 || strcmp(nm, "lpad") == 0 || strcmp(nm, "pad_right") == 0 ||
            strcmp(nm, "rpad") == 0) {
            int left = (strcmp(nm, "pad_left") == 0 || strcmp(nm, "lpad") == 0);
            uint8_t t = ATY_UNKNOWN;
            int32_t a, w, f;
            if (nargs != 2 && nargs != 3) return conv_error(lo, e, ty, "pad 需要 2 或 3 个实参");
            a = lower_expr(lo, e->u.call.args[0], &t);
            w = lower_expr(lo, e->u.call.args[1], &t);
            if (nargs == 3) f = lower_expr(lo, e->u.call.args[2], &t);
            else f = lower_str_lit(lo, " ");
            *ty = ATY_STR;
            return call_rt3(lo, left ? "__gt_pad_left" : "__gt_pad_right", a, w, f);
        }
        if (strcmp(nm, "startswith") == 0 || strcmp(nm, "starts_with") == 0) {
            return call_str_builtin(lo, e, ty, "__gt_startswith", 2, 1);
        }
        if (strcmp(nm, "endswith") == 0 || strcmp(nm, "ends_with") == 0) {
            return call_str_builtin(lo, e, ty, "__gt_endswith", 2, 1);
        }
        if (strcmp(nm, "count") == 0) return call_str_builtin(lo, e, ty, "__gt_str_count", 2, 1);
        if (strcmp(nm, "isnumeric") == 0 || strcmp(nm, "isdigit") == 0) {
            return call_str_builtin(lo, e, ty, "__gt_isnumeric", 1, 1);
        }
        if (strcmp(nm, "utf8_len") == 0) return call_str_builtin(lo, e, ty, "__gt_utf8_len", 1, 1);
        if (strcmp(nm, "reverse") == 0) return call_str_builtin(lo, e, ty, "__gt_reverse", 1, 0);
        if (strcmp(nm, "capitalize") == 0) return call_str_builtin(lo, e, ty, "__gt_capitalize", 1, 0);
        if (strcmp(nm, "ljust") == 0) return call_str_builtin(lo, e, ty, "__gt_ljust", 2, 0);
        if (strcmp(nm, "rjust") == 0) return call_str_builtin(lo, e, ty, "__gt_rjust", 2, 0);
        if (strcmp(nm, "zfill") == 0) return call_str_builtin(lo, e, ty, "__gt_zfill", 2, 0);
        if (strcmp(nm, "center") == 0) return call_str_builtin(lo, e, ty, "__gt_center", 2, 0);
        if (strcmp(nm, "mem_alloc") == 0) {
            uint8_t t = ATY_UNKNOWN;
            if (nargs != 1) return conv_error(lo, e, ty, "mem_alloc 需要 1 个实参");
            *ty = ATY_I64;
            return call_rt1(lo, "__gt_mem_alloc", lower_expr(lo, e->u.call.args[0], &t));
        }
        if (strcmp(nm, "mem_free") == 0) {
            uint8_t t = ATY_UNKNOWN;
            int32_t v;
            if (nargs != 1) return conv_error(lo, e, ty, "mem_free 需要 1 个实参");
            v = lower_expr(lo, e->u.call.args[0], &t);
            *ty = ATY_VOID;
            {
                int32_t d = new_vreg(lo);
                emit_move_imm(lo, d, 0);
                (void)v;
                return d;
            }
        }
        if (strcmp(nm, "mem_store_i64") == 0 || strcmp(nm, "mem_load_i64") == 0 ||
            strcmp(nm, "mem_store_u8") == 0 || strcmp(nm, "mem_load_u8") == 0 ||
            strcmp(nm, "mem_copy") == 0 || strcmp(nm, "mem_set") == 0) {
            const char *sym = strcmp(nm, "mem_store_i64") == 0   ? "__gt_mem_store_i64"
                              : strcmp(nm, "mem_load_i64") == 0  ? "__gt_mem_load_i64"
                              : strcmp(nm, "mem_store_u8") == 0  ? "__gt_mem_store_u8"
                              : strcmp(nm, "mem_load_u8") == 0   ? "__gt_mem_load_u8"
                              : strcmp(nm, "mem_copy") == 0      ? "__gt_mem_copy"
                                                                 : "__gt_mem_set";
            uint8_t t = ATY_UNKNOWN;
            int32_t a, b, c;
            int load = strcmp(nm, "mem_load_i64") == 0 || strcmp(nm, "mem_load_u8") == 0;
            if (nargs != (uint32_t)(load ? 2 : 3)) return conv_error(lo, e, ty, "mem_* 实参个数不对");
            a = lower_expr(lo, e->u.call.args[0], &t);
            b = lower_expr(lo, e->u.call.args[1], &t);
            if (load) {
                *ty = ATY_I64;
                return call_rt2(lo, sym, a, b);
            }
            c = lower_expr(lo, e->u.call.args[2], &t);
            call_rt3(lo, sym, a, b, c);
            *ty = ATY_VOID;
            {
                int32_t d = new_vreg(lo);
                emit_move_imm(lo, d, 0);
                return d;
            }
        }
        if (strcmp(nm, "sb_new") == 0 || strcmp(nm, "str_builder") == 0) {
            if (nargs != 0) return conv_error(lo, e, ty, "sb_new 不需要实参");
            *ty = ATY_I64;
            return call_rt0(lo, "__gt_sb_new");
        }
        if (strcmp(nm, "sb_push") == 0 || strcmp(nm, "sb_push_str") == 0 || strcmp(nm, "sb_append") == 0 ||
            strcmp(nm, "sb_push_int") == 0 || strcmp(nm, "sb_push_i64") == 0 ||
            strcmp(nm, "sb_append_int") == 0 || strcmp(nm, "sb_push_f64") == 0 ||
            strcmp(nm, "sb_push_bool") == 0 || strcmp(nm, "sb_push_char") == 0) {
            const char *sym;
            uint8_t t1 = ATY_UNKNOWN, t2 = ATY_UNKNOWN;
            int32_t h, v;
            if (nargs != 2) return conv_error(lo, e, ty, "sb_push* 需要 2 个实参");
            h = lower_expr(lo, e->u.call.args[0], &t1);
            v = lower_expr(lo, e->u.call.args[1], &t2);
            if (strcmp(nm, "sb_push_int") == 0 || strcmp(nm, "sb_push_i64") == 0 ||
                strcmp(nm, "sb_append_int") == 0) {
                sym = "__gt_sb_push_int";
            } else if (strcmp(nm, "sb_push_f64") == 0) {
                int ok = 0;
                g_used_floats = 1;
                v = coerce_num(lo, v, t2, ATY_F64, &ok);
                sym = "__gt_sb_push_f64";
            } else if (strcmp(nm, "sb_push_bool") == 0) {
                sym = "__gt_sb_push_bool";
            } else if (strcmp(nm, "sb_push_char") == 0) {
                sym = "__gt_sb_push_char";
            } else {
                sym = "__gt_sb_push_str";
            }
            call_rt2(lo, sym, h, v);
            *ty = ATY_VOID;
            {
                int32_t d = new_vreg(lo);
                emit_move_imm(lo, d, 0);
                return d;
            }
        }
        if (strcmp(nm, "sb_pop") == 0) {
            uint8_t t = ATY_UNKNOWN;
            int32_t h;
            if (nargs != 1) return conv_error(lo, e, ty, "sb_pop 需要 1 个实参");
            h = lower_expr(lo, e->u.call.args[0], &t);
            call_rt1(lo, "__gt_sb_pop", h);
            *ty = ATY_VOID;
            {
                int32_t d = new_vreg(lo);
                emit_move_imm(lo, d, 0);
                return d;
            }
        }
        if (strcmp(nm, "sb_finish") == 0) {
            uint8_t t = ATY_UNKNOWN;
            if (nargs != 1) return conv_error(lo, e, ty, "sb_finish 需要 1 个实参");
            *ty = ATY_STR;
            return call_rt1(lo, "__gt_sb_finish", lower_expr(lo, e->u.call.args[0], &t));
        }
        if (strcmp(nm, "sha256") == 0) return call_str_builtin(lo, e, ty, "__gt_sha256", 1, 0);
        if (strcmp(nm, "hmac_sha256") == 0) return call_str_builtin(lo, e, ty, "__gt_hmac_sha256", 2, 0);
        if (strcmp(nm, "hex_encode") == 0) return call_str_builtin(lo, e, ty, "__gt_hex_encode", 1, 0);
        if (strcmp(nm, "hex_decode") == 0) return call_str_builtin(lo, e, ty, "__gt_hex_decode", 1, 0);
        if (strcmp(nm, "sha256_hexlen") == 0) return call_str_builtin(lo, e, ty, "__gt_sha256_hexlen", 0, 1);
        if (strcmp(nm, "sha512_hexlen") == 0) return call_str_builtin(lo, e, ty, "__gt_sha512_hexlen", 0, 1);
        if (strcmp(nm, "fn_addr") == 0) {
            int32_t r;
            GtOperand ad[2];
            uint8_t t = ATY_UNKNOWN;
            if (nargs != 1) return conv_error(lo, e, ty, "fn_addr 需要 1 个实参");
            if (e->u.call.args[0]->kind == AX_IDENT) {
                const char *fname = e->u.call.args[0]->u.ident.name;
                r = new_vreg(lo);
                ad[0] = gt_op_vreg(r, 8);
                ad[1] = gt_op_sym(gt_func_intern(lo->f, fname), 8);
                emit(lo, GT_OP_ADDR, ad, 2);
                *ty = ATY_I64;
                return r;
            }
            r = lower_expr(lo, e->u.call.args[0], &t);
            *ty = ATY_I64;
            return r;
        }
        if (strcmp(nm, "chan_send_batch") == 0) {
            uint8_t ct = ATY_UNKNOWN, lt = ATY_UNKNOWN;
            int32_t h, l;
            if (nargs != 2) return conv_error(lo, e, ty, "chan_send_batch 需要 2 个实参");
            h = lower_expr(lo, e->u.call.args[0], &ct);
            l = lower_expr(lo, e->u.call.args[1], &lt);
            *ty = ATY_I64;
            return call_rt2(lo, "__gt_chan_send_batch", h, l);
        }
        if (strcmp(nm, "chan_recv_batch") == 0) {
            uint8_t ct = ATY_UNKNOWN, nt = ATY_UNKNOWN;
            uint8_t et = ATY_UNKNOWN;
            int32_t h, n;
            if (nargs != 2) return conv_error(lo, e, ty, "chan_recv_batch 需要 2 个实参");
            h = lower_expr(lo, e->u.call.args[0], &ct);
            n = lower_expr(lo, e->u.call.args[1], &nt);
            *ty = ensure_agg_ty(1, &et, 1);
            return call_rt2(lo, "__gt_chan_recv_batch", h, n);
        }
        if (strcmp(nm, "seed") == 0) {
            uint8_t t = ATY_UNKNOWN;
            int32_t d;
            if (nargs != 1) return conv_error(lo, e, ty, "seed 需要 1 个实参");
            call_rt1(lo, "__gt_seed", lower_expr(lo, e->u.call.args[0], &t));
            *ty = ATY_VOID;
            d = new_vreg(lo);
            emit_move_imm(lo, d, 0);
            return d;
        }
        if (strcmp(nm, "random") == 0) {
            if (nargs != 0) return conv_error(lo, e, ty, "random 不需要实参");
            g_used_floats = 1;
            *ty = ATY_F64;
            return call_rt0(lo, "__gt_random");
        }
        if (strcmp(nm, "randint") == 0 || strcmp(nm, "randrange") == 0) {
            uint8_t t = ATY_UNKNOWN;
            int32_t a, b;
            if (nargs != 2) return conv_error(lo, e, ty, "randint/randrange 需要 2 个实参");
            a = lower_expr(lo, e->u.call.args[0], &t);
            b = lower_expr(lo, e->u.call.args[1], &t);
            *ty = ATY_I64;
            return call_rt2(lo, strcmp(nm, "randint") == 0 ? "__gt_randint" : "__gt_randrange", a, b);
        }
        if (strcmp(nm, "uniform") == 0 || strcmp(nm, "gauss") == 0) {
            uint8_t t1 = ATY_UNKNOWN, t2 = ATY_UNKNOWN;
            int32_t a, b;
            int ok1 = 0, ok2 = 0;
            if (nargs != 2) return conv_error(lo, e, ty, "uniform/gauss 需要 2 个实参");
            a = lower_expr(lo, e->u.call.args[0], &t1);
            b = lower_expr(lo, e->u.call.args[1], &t2);
            g_used_floats = 1;
            a = coerce_num(lo, a, t1, ATY_F64, &ok1);
            b = coerce_num(lo, b, t2, ATY_F64, &ok2);
            *ty = ATY_F64;
            return call_rt2(lo, strcmp(nm, "uniform") == 0 ? "__gt_uniform" : "__gt_gauss", a, b);
        }
        if (strcmp(nm, "choice") == 0) return call_str_builtin(lo, e, ty, "__gt_choice", 1, 0);
        if (strcmp(nm, "shuffle") == 0) return call_str_builtin(lo, e, ty, "__gt_shuffle", 1, 0);
        if (strcmp(nm, "sample") == 0) return call_str_builtin(lo, e, ty, "__gt_sample", 2, 0);
        if (strcmp(nm, "entropy_random_hex") == 0 || strcmp(nm, "random_hex") == 0) {
            return call_str_builtin(lo, e, ty, "__gt_entropy_hex", 1, 0);
        }
        if (strcmp(nm, "entropy_random_int") == 0) {
            return call_str_builtin(lo, e, ty, "__gt_entropy_int", 1, 1);
        }
        if (strcmp(nm, "entropy_random_bytes") == 0) {
            return call_str_builtin(lo, e, ty, "__gt_entropy_bytes", 1, 0);
        }
        if (strcmp(nm, "entropy_uuid") == 0 || strcmp(nm, "uuid") == 0) {
            return call_str_builtin(lo, e, ty, "__gt_entropy_uuid", 0, 0);
        }
        if (strcmp(nm, "core_version") == 0) return call_str_builtin(lo, e, ty, "__gt_core_version", 0, 0);
        if (strcmp(nm, "core_echo") == 0) return call_str_builtin(lo, e, ty, "__gt_core_echo", 1, 0);
        if (strcmp(nm, "core_free") == 0) {
            uint8_t t = ATY_UNKNOWN;
            int32_t d;
            if (nargs != 1) return conv_error(lo, e, ty, "core_free 需要 1 个实参");
            lower_expr(lo, e->u.call.args[0], &t);
            *ty = ATY_VOID;
            d = new_vreg(lo);
            emit_move_imm(lo, d, 0);
            return d;
        }
        if (strcmp(nm, "json_escape") == 0) return call_str_builtin(lo, e, ty, "__gt_json_escape", 1, 0);
        if (strcmp(nm, "json_dumps") == 0) return call_str_builtin(lo, e, ty, "__gt_json_dumps", 1, 0);
        if (strcmp(nm, "json_loads") == 0 || strcmp(nm, "json_unquote") == 0) {
            return call_str_builtin(lo, e, ty, "__gt_json_loads", 1, 0);
        }
        if (strcmp(nm, "json_minify") == 0) return call_str_builtin(lo, e, ty, "__gt_json_minify", 1, 0);
        if (strcmp(nm, "json_pretty") == 0) return call_str_builtin(lo, e, ty, "__gt_json_pretty", 1, 0);
        if (strcmp(nm, "json_valid") == 0) return call_str_builtin(lo, e, ty, "__gt_json_valid", 1, 1);
        if (strcmp(nm, "json_number") == 0) return call_str_builtin(lo, e, ty, "__gt_json_number", 1, 0);
        if (strcmp(nm, "json_number_f") == 0) {
            uint8_t t = ATY_UNKNOWN;
            int32_t v;
            int ok = 0;
            if (nargs != 1) return conv_error(lo, e, ty, "json_number_f 需要 1 个实参");
            v = lower_expr(lo, e->u.call.args[0], &t);
            g_used_floats = 1;
            v = coerce_num(lo, v, t, ATY_F64, &ok);
            *ty = ATY_STR;
            return call_rt1(lo, "__gt_json_number_f", v);
        }
        if (strcmp(nm, "json_bool") == 0) return call_str_builtin(lo, e, ty, "__gt_json_bool", 1, 0);
        if (strcmp(nm, "json_null") == 0) return call_str_builtin(lo, e, ty, "__gt_json_null", 0, 0);
        if (strcmp(nm, "json_array") == 0) return call_str_builtin(lo, e, ty, "__gt_json_array", 1, 0);
        if (strcmp(nm, "json_object") == 0) return call_str_builtin(lo, e, ty, "__gt_json_object", 1, 0);
        if (strcmp(nm, "toml_loads") == 0) return call_str_builtin(lo, e, ty, "__gt_toml_loads", 1, 0);
        if (strcmp(nm, "toml_dumps") == 0) return call_str_builtin(lo, e, ty, "__gt_toml_dumps", 1, 0);
        if (strcmp(nm, "assert") == 0) {            uint8_t t = ATY_UNKNOWN;
            int32_t c, m;
            if (nargs < 1 || nargs > 2) return conv_error(lo, e, ty, "assert 需要 1 或 2 个实参");
            c = lower_expr(lo, e->u.call.args[0], &t);
            if (nargs == 2) m = lower_expr(lo, e->u.call.args[1], &t);
            else m = lower_str_lit(lo, "condition");
            call_rt2(lo, "__gt_assert", c, m);
            *ty = ATY_VOID;
            {
                int32_t d = new_vreg(lo);
                emit_move_imm(lo, d, 0);
                return d;
            }
        }
        if (strcmp(nm, "push") == 0 || strcmp(nm, "append") == 0) {
            uint8_t ct = ATY_UNKNOWN, vt = ATY_UNKNOWN;
            int32_t h, v;
            if (nargs != 2) return conv_error(lo, e, ty, "push 需要 2 个实参");
            h = lower_expr(lo, e->u.call.args[0], &ct);
            v = lower_expr(lo, e->u.call.args[1], &vt);
            if (is_set_ty(ct)) {
                v = cont_coerce(lo, ct, v, vt, e->u.call.args[1]);
                refine_cont(lo, e->u.call.args[0], ct, vt, 2);
                call_rt2(lo, "__gt_set_insert", h, v);
            } else if (is_list_ty(ct)) {
                v = cont_coerce(lo, ct, v, vt, e->u.call.args[1]);
                refine_cont(lo, e->u.call.args[0], ct, vt, 1);
                call_rt2(lo, "__gt_list_push", h, v);
            } else {
                return conv_error(lo, e, ty, "push 的第一个实参必须是 list 或 set");
            }
            *ty = ATY_VOID;
            {
                int32_t d = new_vreg(lo);
                emit_move_imm(lo, d, 0);
                return d;
            }
        }
        if (strcmp(nm, "pop") == 0) {
            uint8_t ct = ATY_UNKNOWN;
            int32_t h;
            if (nargs != 1) return conv_error(lo, e, ty, "pop 需要 1 个实参");
            h = lower_expr(lo, e->u.call.args[0], &ct);
            if (!is_list_ty(ct)) return conv_error(lo, e, ty, "pop 只能用于 list");
            *ty = cont_elem_ty(ct);
            return call_rt1(lo, "__gt_list_pop", h);
        }
        if (strcmp(nm, "at") == 0 || strcmp(nm, "get") == 0) {
            uint8_t ct = ATY_UNKNOWN, kt = ATY_UNKNOWN;
            int32_t h, k;
            if (nargs != 2) return conv_error(lo, e, ty, "at 需要 2 个实参");
            h = lower_expr(lo, e->u.call.args[0], &ct);
            k = lower_expr(lo, e->u.call.args[1], &kt);
            if (is_map_ty(ct)) {
                *ty = map_val_ty(ct);
                return call_rt2(lo, "__gt_map_get", h, k);
            }
            if (is_list_ty(ct) || is_set_ty(ct)) {
                *ty = cont_elem_ty(ct);
                return call_rt2(lo, "__gt_list_get", h, k);
            }
            return conv_error(lo, e, ty, "at 的第一个实参必须是容器");
        }
        if (strcmp(nm, "insert") == 0) {
            uint8_t ct = ATY_UNKNOWN, kt = ATY_UNKNOWN, vt = ATY_UNKNOWN;
            int32_t h, k, v;
            if (nargs < 2) return conv_error(lo, e, ty, "insert 需要至少 2 个实参");
            h = lower_expr(lo, e->u.call.args[0], &ct);
            if (is_map_ty(ct)) {
                if (nargs != 3) return conv_error(lo, e, ty, "insert(map, k, v) 需要 3 个实参");
                k = lower_expr(lo, e->u.call.args[1], &kt);
                v = lower_expr(lo, e->u.call.args[2], &vt);
                call_rt3(lo, "__gt_map_insert", h, k, v);
            } else if (is_set_ty(ct)) {
                k = lower_expr(lo, e->u.call.args[1], &kt);
                k = cont_coerce(lo, ct, k, kt, e->u.call.args[1]);
                refine_cont(lo, e->u.call.args[0], ct, kt, 2);
                call_rt2(lo, "__gt_set_insert", h, k);
            } else {
                return conv_error(lo, e, ty, "insert 的第一个实参必须是 map 或 set");
            }
            *ty = ATY_VOID;
            {
                int32_t d = new_vreg(lo);
                emit_move_imm(lo, d, 0);
                return d;
            }
        }
        if (strcmp(nm, "has") == 0 || strcmp(nm, "contains") == 0) {
            uint8_t ct = ATY_UNKNOWN, kt = ATY_UNKNOWN;
            int32_t h, k;
            if (nargs != 2) return conv_error(lo, e, ty, "has 需要 2 个实参");
            h = lower_expr(lo, e->u.call.args[0], &ct);
            k = lower_expr(lo, e->u.call.args[1], &kt);
            *ty = ATY_BOOL;
            if (is_map_ty(ct)) return call_rt2(lo, "__gt_map_has", h, k);
            if (is_set_ty(ct)) return call_rt2(lo, "__gt_set_has", h, k);
            if (is_list_ty(ct)) return call_rt2(lo, "__gt_list_has", h, k);
            return conv_error(lo, e, ty, "has 的第一个实参必须是容器");
        }
        if (strcmp(nm, "remove") == 0) {
            uint8_t ct = ATY_UNKNOWN, kt = ATY_UNKNOWN;
            int32_t h, k;
            if (nargs != 2) return conv_error(lo, e, ty, "remove 需要 2 个实参");
            h = lower_expr(lo, e->u.call.args[0], &ct);
            k = lower_expr(lo, e->u.call.args[1], &kt);
            if (is_map_ty(ct)) call_rt2(lo, "__gt_map_remove", h, k);
            else if (is_set_ty(ct)) call_rt2(lo, "__gt_set_remove", h, k);
            else if (is_list_ty(ct)) call_rt2(lo, "__gt_list_remove", h, k);
            else return conv_error(lo, e, ty, "remove 的第一个实参必须是容器");
            *ty = ATY_VOID;
            {
                int32_t d = new_vreg(lo);
                emit_move_imm(lo, d, 0);
                return d;
            }
        }
        if (strcmp(nm, "keys") == 0 || strcmp(nm, "values") == 0) {
            uint8_t ct = ATY_UNKNOWN;
            int32_t h;
            uint8_t et;
            if (nargs != 1) return conv_error(lo, e, ty, "keys/values 需要 1 个实参");
            h = lower_expr(lo, e->u.call.args[0], &ct);
            if (!is_map_ty(ct)) return conv_error(lo, e, ty, "keys/values 只能用于 map");
            et = strcmp(nm, "keys") == 0 ? map_key_ty(ct) : map_val_ty(ct);
            *ty = ensure_agg_ty(1, &et, 1);
            return call_rt1(lo, strcmp(nm, "keys") == 0 ? "__gt_map_keys" : "__gt_map_values", h);
        }
    }
    /* 方法调用 obj.m(...)：解析为限定名函数 Type.m(obj, ...) */
    if (e->u.call.callee->kind == AX_FIELD) {
        AstExpr *fe = e->u.call.callee;
        uint8_t bt = ATY_UNKNOWN;
        int32_t base = lower_expr(lo, fe->u.field.base, &bt);
        StructDef *sd = struct_def_of_ty(lo, bt);
        char qname[256];
        FnSig *msig;
        int32_t pv[1];
        uint8_t pt[1];
        if (is_dyn_ty(bt)) return lower_dyn_method(lo, e, base, bt, ty);
        if (!sd) {
            lerr(lo, fe->line, fe->col, "E203", "方法调用要求结构体，实际是 %s", ty_name(lo, bt));
            *ty = ATY_UNKNOWN;
            dst = new_vreg(lo);
            emit_move_imm(lo, dst, 0);
            return dst;
        }
        snprintf(qname, sizeof(qname), "%s.%s", sd->name, fe->u.field.name);
        msig = find_sig(lo, qname);
        if (!msig) {
            int fi = field_index(sd, fe->u.field.name);
            if (fi >= 0 && is_closure_ty(sd->ftypes[fi])) {
                /* 字段里存的是闭包：按闭包调用 */
                return emit_indirect(lo, e, base + fi, sd->ftypes[fi], ty);
            }
            lerr(lo, fe->line, fe->col, "E102", "结构体 `%s` 没有方法 `%s`", sd->name, fe->u.field.name);
            *ty = ATY_UNKNOWN;
            dst = new_vreg(lo);
            emit_move_imm(lo, dst, 0);
            return dst;
        }
        pv[0] = base;
        pt[0] = bt;
        return emit_call_sig(lo, msig, e, pv, pt, 1, ty);
    }
    if (e->u.call.callee->kind != AX_IDENT) {
        return lower_indirect(lo, e, ty);
    }
    sig = find_sig(lo, e->u.call.callee->u.ident.name);
    if (!sig) {
        if (lookup_var(lo, e->u.call.callee->u.ident.name)) return lower_indirect(lo, e, ty);
        lerr(lo, e->line, e->col, "E102", "未定义的函数 `%s`", e->u.call.callee->u.ident.name);
        *ty = ATY_UNKNOWN;
        dst = new_vreg(lo);
        emit_move_imm(lo, dst, 0);
        return dst;
    }
    return emit_call_sig(lo, sig, e, NULL, NULL, 0, ty);
}

static int32_t lower_if_expr(Lo *lo, AstExpr *e, uint8_t *ty) {
    int32_t dst = new_vreg(lo);
    int32_t agg_dst = -1;
    uint8_t agg_ty = ATY_UNKNOWN;
    uint32_t agg_slots = 0;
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
            lerr(lo, br->cond->line, br->cond->col, "E205", "if 条件必须是 bool，实际是 %s", ty_name(lo, ct));
        }
        then_b = mkblock(lo); /* fallthrough */
        emit_jcc_pending(lo, GT_CC_E, c, &next_pl);
        gb(lo, then_b);
        {
            uint8_t bt = ATY_UNKNOWN;
            int32_t v = lower_block_value(lo, br->body, br->nbody, &bt);
            if (is_multi_ty(bt)) {
                agg_merge(lo, &agg_dst, &agg_ty, &agg_slots, v, bt, br->cond->line, br->cond->col, "if");
            } else if (v >= 0) {
                emit_move(lo, dst, v);
            } else {
                emit_move_imm(lo, dst, 0);
            }
            if (!have_ty && bt != ATY_VOID && bt != ATY_UNKNOWN) {
                val_ty = bt;
                have_ty = 1;
            } else if (have_ty && bt != ATY_VOID && bt != ATY_UNKNOWN && bt != val_ty &&
                       !enum_family_compat(lo, bt, val_ty)) {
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
        if (is_multi_ty(bt)) {
            agg_merge(lo, &agg_dst, &agg_ty, &agg_slots, v, bt, e->line, e->col, "if");
        } else if (v >= 0) {
            emit_move(lo, dst, v);
        } else {
            emit_move_imm(lo, dst, 0);
        }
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
    return agg_dst >= 0 ? agg_dst : dst;
}

/* ---------------- match / if let / while let ---------------- */

static void check_match_exhaustive(Lo *lo, AstExpr *e, uint8_t st) {
    EnumDef *ed = enum_def_of_ty(lo, st);
    uint8_t *seen = NULL;
    int has_wild = 0, seen_true = 0, seen_false = 0;
    uint32_t i;
    if (ed && ed->nvariants) seen = (uint8_t *)gt_xcalloc(ed->nvariants, 1);
    for (i = 0; i < e->u.match.narms; i++) {
        AstArm *a = &e->u.match.arms[i];
        AstPattern *pat = a->pat;
        if (a->guard) continue; /* 带守卫的分支不计入穷尽性 */
        if (pat->kind == AP_WILD || pat->kind == AP_BIND) has_wild = 1;
        else if (pat->kind == AP_VARIANT && ed) {
            int vi = enum_variant_index(ed, pat->u.variant.vname);
            if (vi >= 0) seen[vi] = 1;
        } else if (pat->kind == AP_LIT) {
            if (pat->u.lit->kind == AX_BOOL) {
                if (pat->u.lit->u.ival) seen_true = 1;
                else seen_false = 1;
            }
        }
    }
    if (st == ATY_BOOL) {
        if (!has_wild && !(seen_true && seen_false)) {
            lerr(lo, e->line, e->col, "E208", "match 分支未穷尽：bool 需要同时覆盖 true/false 或使用 `_`");
        }
    } else if (ed) {
        if (!has_wild) {
            for (i = 0; i < ed->nvariants; i++) {
                if (!seen[i]) {
                    lerr(lo, e->line, e->col, "E208", "match 分支未穷尽：缺少变体 `%s::%s`，或用 `_` 兜底",
                         ed->name, ed->variants[i].name);
                    break;
                }
            }
        }
    } else if (st == ATY_I64 || st == ATY_STR || is_float_ty(st)) {
        if (!has_wild) {
            lerr(lo, e->line, e->col, "E208", "match 分支未穷尽：%s 主体需要 `_` 兜底", ty_name(lo, st));
        }
    }
    free(seen);
}

static int32_t lower_match(Lo *lo, AstExpr *e, uint8_t *ty) {
    uint8_t st = ATY_UNKNOWN;
    int32_t sv = lower_expr(lo, e->u.match.subj, &st);
    int32_t dst = new_vreg(lo);
    int32_t agg_dst = -1;
    uint8_t agg_ty = ATY_UNKNOWN;
    uint32_t agg_slots = 0;
    PList end_pl;
    uint8_t val_ty = ATY_UNKNOWN;
    int have_ty = 0;
    uint32_t i;
    memset(&end_pl, 0, sizeof(end_pl));
    emit_move_imm(lo, dst, 0);
    check_match_exhaustive(lo, e, st);
    for (i = 0; i < e->u.match.narms; i++) {
        AstArm *a = &e->u.match.arms[i];
        PList fail_pl;
        uint32_t then_b, fail_b;
        memset(&fail_pl, 0, sizeof(fail_pl));
        push_scope(lo);
        {
            int32_t c = lower_pat_cond(lo, a->pat, sv, st);
            if (a->guard) {
                uint8_t gt = ATY_UNKNOWN;
                int32_t g = lower_expr(lo, a->guard, &gt);
                int32_t t;
                if (gt != ATY_BOOL && gt != ATY_UNKNOWN) {
                    lerr(lo, a->guard->line, a->guard->col, "E201", "match 守卫必须是 bool，实际是 %s",
                         ty_name(lo, gt));
                }
                t = new_vreg(lo);
                emit_bin(lo, GT_OP_AND, t, c, g);
                c = t;
            }
            then_b = mkblock(lo);
            emit_jcc_pending(lo, GT_CC_E, c, &fail_pl);
            gb(lo, then_b);
        }
        {
            uint8_t bt = ATY_UNKNOWN;
            int32_t v = lower_block_value(lo, a->body, a->nbody, &bt);
            if (is_multi_ty(bt)) {
                agg_merge(lo, &agg_dst, &agg_ty, &agg_slots, v, bt, e->line, e->col, "match");
            } else if (v >= 0) {
                emit_move(lo, dst, v);
            } else {
                emit_move_imm(lo, dst, 0);
            }
            if (!have_ty && bt != ATY_VOID && bt != ATY_UNKNOWN) {
                val_ty = bt;
                have_ty = 1;
            } else if (have_ty && bt != ATY_VOID && bt != ATY_UNKNOWN && bt != val_ty &&
                       !enum_family_compat(lo, bt, val_ty)) {
                lerr(lo, e->line, e->col, "E201", "match 各分支类型不一致");
            }
        }
        if (!lo->cur_term) emit_jmp_pending(lo, &end_pl);
        fail_b = mkblock(lo);
        plist_patch(lo, &fail_pl, fail_b);
        gb(lo, fail_b);
        pop_scope(lo);
    }
    if (!lo->cur_term) emit_jmp_pending(lo, &end_pl);
    {
        uint32_t end_b = mkblock(lo);
        plist_patch(lo, &end_pl, end_b);
        gb(lo, end_b);
    }
    *ty = have_ty ? val_ty : ATY_I64;
    return agg_dst >= 0 ? agg_dst : dst;
}

static void lower_iflet(Lo *lo, AstStmt *s) {
    uint8_t st = ATY_UNKNOWN;
    int32_t sv = lower_expr(lo, s->u.iflet.subj, &st);
    PList fail_pl, end_pl;
    uint32_t then_b, else_b, end_b;
    memset(&fail_pl, 0, sizeof(fail_pl));
    memset(&end_pl, 0, sizeof(end_pl));
    push_scope(lo);
    {
        int32_t c = lower_pat_cond(lo, s->u.iflet.pat, sv, st);
        then_b = mkblock(lo);
        emit_jcc_pending(lo, GT_CC_E, c, &fail_pl);
        gb(lo, then_b);
    }
    lower_body(lo, s->u.iflet.body, s->u.iflet.nbody, 0);
    if (!lo->cur_term) emit_jmp_pending(lo, &end_pl);
    else_b = mkblock(lo);
    plist_patch(lo, &fail_pl, else_b);
    gb(lo, else_b);
    pop_scope(lo);
    lower_body(lo, s->u.iflet.else_body, s->u.iflet.nelse, 1);
    if (!lo->cur_term) emit_jmp_pending(lo, &end_pl);
    end_b = mkblock(lo);
    plist_patch(lo, &end_pl, end_b);
    gb(lo, end_b);
}

static void lower_whilelet(Lo *lo, AstStmt *s) {
    uint32_t cond_b, body_b, end_b;
    int level;
    cond_b = mkblock(lo);
    emit_jmp(lo, cond_b);
    gb(lo, cond_b);
    push_scope(lo);
    level = lo->nloops;
    memset(&lo->pl_brk[level], 0, sizeof(PList));
    memset(&lo->pl_cont[level], 0, sizeof(PList));
    lo->loop_label[level] = s->u.whilelet.label;
    {
        uint8_t st = ATY_UNKNOWN;
        int32_t sv = lower_expr(lo, s->u.whilelet.subj, &st);
        int32_t c = lower_pat_cond(lo, s->u.whilelet.pat, sv, st);
        body_b = mkblock(lo);
        emit_jcc_pending(lo, GT_CC_E, c, &lo->pl_brk[level]);
    }
    gb(lo, body_b);
    lo->nloops = level + 1;
    lower_body(lo, s->u.whilelet.body, s->u.whilelet.nbody, 0);
    lo->nloops = level;
    if (!lo->cur_term) emit_jmp_pending(lo, &lo->pl_cont[level]);
    end_b = mkblock(lo);
    plist_patch(lo, &lo->pl_cont[level], cond_b);
    plist_patch(lo, &lo->pl_brk[level], end_b);
    gb(lo, end_b);
    pop_scope(lo);
}

static int32_t lower_binary(Lo *lo, AstExpr *e, uint8_t *ty) {
    AstBinOp op = (AstBinOp)e->u.bin.op;
    uint8_t lt = ATY_UNKNOWN, rt = ATY_UNKNOWN;
    int32_t a = lower_expr(lo, e->u.bin.l, &lt);

    if (op == AB_IN) {
        int32_t b = lower_expr(lo, e->u.bin.r, &rt);
        *ty = ATY_BOOL;
        if (is_list_ty(rt)) return call_rt2(lo, "__gt_list_has", b, a);
        if (is_set_ty(rt)) return call_rt2(lo, "__gt_set_has", b, a);
        if (is_map_ty(rt)) return call_rt2(lo, "__gt_map_has", b, a);
        lerr(lo, e->line, e->col, "E203", "in 只支持 list/set/map，实际是 %s", ty_name(lo, rt));
        {
            int32_t d = new_vreg(lo);
            emit_move_imm(lo, d, 0);
            return d;
        }
    }
    if (op == AB_COALESCE) {
        PList else_pl, end_pl;
        uint32_t some_b, none_b, end_b;
        int32_t dst = new_vreg(lo);
        int32_t b;
        memset(&else_pl, 0, sizeof(else_pl));
        memset(&end_pl, 0, sizeof(end_pl));
        if (!ATY_IS_ENUM(lt)) {
            lerr(lo, e->line, e->col, "E203", "?? 只适用于 Option，实际是 %s", ty_name(lo, lt));
        }
        {
            int32_t z = new_vreg(lo);
            emit_move_imm(lo, z, 0);
            /* tag == 0（Some）继续，否则走右值 */
            emit_cmp_jcc_pending(lo, a, z, GT_CC_NE, &else_pl);
        }
        some_b = mkblock(lo);
        gb(lo, some_b);
        emit_move(lo, dst, a + 1);
        if (!lo->cur_term) emit_jmp_pending(lo, &end_pl);
        none_b = mkblock(lo);
        plist_patch(lo, &else_pl, none_b);
        gb(lo, none_b);
        b = lower_expr(lo, e->u.bin.r, &rt);
        emit_move(lo, dst, b);
        if (!lo->cur_term) emit_jmp_pending(lo, &end_pl);
        end_b = mkblock(lo);
        plist_patch(lo, &end_pl, end_b);
        gb(lo, end_b);
        *ty = rt != ATY_UNKNOWN ? rt : ATY_UNKNOWN;
        return dst;
    }

    if (op == AB_LAND || op == AB_LOR) {
        if (lt != ATY_BOOL && lt != ATY_UNKNOWN) {
            lerr(lo, e->line, e->col, "E201", "逻辑运算符要求 bool，实际是 %s", ty_name(lo, lt));
        }
        return lower_logic(lo, op, a, e->u.bin.r, ty);
    }

    {
        int32_t b = lower_expr(lo, e->u.bin.r, &rt);
        bool is_cmp = op == AB_EQ || op == AB_NE || op == AB_LT || op == AB_LE || op == AB_GT || op == AB_GE;
        if (lt == ATY_STR || rt == ATY_STR) {
            if (lt == ATY_STR && rt == ATY_STR && op == AB_ADD) {
                *ty = ATY_STR;
                return call_rt2(lo, "__gt_str_concat", a, b);
            }
            if (lt == ATY_STR && rt == ATY_STR && (op == AB_EQ || op == AB_NE)) {
                *ty = ATY_BOOL;
                return call_rt2(lo, op == AB_EQ ? "__gt_str_eq" : "__gt_str_ne", a, b);
            }
            lerr(lo, e->line, e->col, "E203", "字符串仅支持 + 拼接与 ==/!= 比较");
            *ty = ATY_UNKNOWN;
            {
                int32_t d = new_vreg(lo);
                emit_move_imm(lo, d, 0);
                return d;
            }
        }
        if (lt == ATY_DEC || rt == ATY_DEC) {
            const char *sym = NULL;
            int ok1 = 1, ok2 = 1;
            a = coerce_num(lo, a, lt, ATY_DEC, &ok1);
            b = coerce_num(lo, b, rt, ATY_DEC, &ok2);
            if (!ok1 || !ok2) {
                lerr(lo, e->line, e->col, "E202", "十进制运算类型不兼容：%s 与 %s", ty_name(lo, lt),
                     ty_name(lo, rt));
                *ty = ATY_UNKNOWN;
                {
                    int32_t d = new_vreg(lo);
                    emit_move_imm(lo, d, 0);
                    return d;
                }
            }
            if (is_cmp) {
                int32_t c = call_rt2(lo, "__gt_dec_cmp", a, b);
                int32_t z = new_vreg(lo);
                emit_move_imm(lo, z, 0);
                *ty = ATY_BOOL;
                return lower_compare(lo, op, c, z);
            }
            switch (op) {
            case AB_ADD: sym = "__gt_dec_add"; break;
            case AB_SUB: sym = "__gt_dec_sub"; break;
            case AB_MUL: sym = "__gt_dec_mul"; break;
            case AB_DIV:
            case AB_IDIV: sym = "__gt_dec_div"; break;
            case AB_MOD: sym = "__gt_dec_rem"; break;
            default: sym = NULL; break;
            }
            if (!sym) {
                lerr(lo, e->line, e->col, "E203", "decimal 不支持该二元运算");
                *ty = ATY_UNKNOWN;
                {
                    int32_t d = new_vreg(lo);
                    emit_move_imm(lo, d, 0);
                    return d;
                }
            }
            *ty = ATY_DEC;
            return call_rt2(lo, sym, a, b);
        }
        if (is_float_ty(lt) || is_float_ty(rt)) {
            uint8_t ft = (lt == ATY_F64 || rt == ATY_F64) ? ATY_F64 : ATY_F32;
            const char *sym = NULL;
            int ok1 = 1, ok2 = 1;
            g_used_floats = 1;
            if (op == AB_MOD || op == AB_SHL || op == AB_SHR || op == AB_BAND || op == AB_BOR ||
                op == AB_BXOR) {
                lerr(lo, e->line, e->col, "E203", "浮点不支持位运算或取模");
                *ty = ATY_UNKNOWN;
                {
                    int32_t d = new_vreg(lo);
                    emit_move_imm(lo, d, 0);
                    return d;
                }
            }
            a = coerce_num(lo, a, lt, ft, &ok1);
            b = coerce_num(lo, b, rt, ft, &ok2);
            if (!ok1 || !ok2) {
                lerr(lo, e->line, e->col, "E202", "浮点运算类型不兼容：%s 与 %s", ty_name(lo, lt),
                     ty_name(lo, rt));
                *ty = ATY_UNKNOWN;
                {
                    int32_t d = new_vreg(lo);
                    emit_move_imm(lo, d, 0);
                    return d;
                }
            }
            if (is_cmp) {
                *ty = ATY_BOOL;
                return call_rt2(lo, float_cmp_sym(ft, op), a, b);
            }
            sym = float_bin_sym(ft, op);
            if (!sym) {
                lerr(lo, e->line, e->col, "E203", "浮点不支持该二元运算");
                *ty = ATY_UNKNOWN;
                {
                    int32_t d = new_vreg(lo);
                    emit_move_imm(lo, d, 0);
                    return d;
                }
            }
            *ty = ft;
            return call_rt2(lo, sym, a, b);
        }
        if (ATY_IS_ENUM(lt) || ATY_IS_ENUM(rt)) {
            if (lt != rt) {
                lerr(lo, e->line, e->col, "E202", "枚举运算两侧类型不一致：%s 与 %s", ty_name(lo, lt),
                     ty_name(lo, rt));
            } else if (op == AB_EQ || op == AB_NE) {
                *ty = ATY_BOOL;
                return lower_compare(lo, op, a, b); /* 文档：枚举 ==/!= 只比较 tag */
            } else {
                lerr(lo, e->line, e->col, "E203", "枚举仅支持 ==/!=（%s）", ty_name(lo, lt));
            }
            *ty = ATY_UNKNOWN;
            {
                int32_t d = new_vreg(lo);
                emit_move_imm(lo, d, 0);
                return d;
            }
        }
        if (ATY_IS_STRUCT(lt) || ATY_IS_STRUCT(rt)) {
            uint8_t st = ATY_IS_STRUCT(lt) ? lt : rt;
            StructDef *sd = struct_def_of_ty(lo, st);
            const char *mname = NULL;
            switch (op) {
            case AB_ADD: mname = "add"; break;
            case AB_SUB: mname = "sub"; break;
            case AB_MUL: mname = "mul"; break;
            case AB_DIV:
            case AB_IDIV: mname = "div"; break;
            case AB_MOD: mname = "rem"; break;
            case AB_EQ: mname = "eq"; break;
            case AB_NE: mname = "eq"; break;
            case AB_LT: mname = "lt"; break;
            case AB_LE: mname = "le"; break;
            case AB_GT: mname = "gt"; break;
            case AB_GE: mname = "ge"; break;
            default: mname = NULL; break;
            }
            if (sd && mname) {
                char qname[256];
                FnSig *msig;
                int32_t vals[2];
                uint8_t tys[2];
                snprintf(qname, sizeof(qname), "%s.%s", sd->name, mname);
                msig = find_sig(lo, qname);
                if (msig) {
                    int32_t r;
                    vals[0] = a;
                    tys[0] = lt;
                    if (msig->nparams > 1) {
                        vals[1] = b;
                        tys[1] = rt;
                    }
                    r = emit_call_ready(lo, msig, vals, tys, msig->nparams, ty, e->line, e->col);
                    if (op == AB_NE && *ty == ATY_BOOL) {
                        int32_t inv = new_vreg(lo);
                        int32_t one = new_vreg(lo);
                        emit_move_imm(lo, one, 1);
                        emit_bin(lo, GT_OP_XOR, inv, r, one);
                        return inv;
                    }
                    return r;
                }
            }
            lerr(lo, e->line, e->col, "E203", "结构体暂不支持算术/比较运算（%s）", ty_name(lo, st));
            *ty = ATY_UNKNOWN;
            {
                int32_t d = new_vreg(lo);
                emit_move_imm(lo, d, 0);
                return d;
            }
        }
        if (!is_cmp && (lt == ATY_BOOL || rt == ATY_BOOL)) {
            lerr(lo, e->line, e->col, "E203", "算术/位运算不支持 bool（%s）", ty_name(lo, lt == ATY_BOOL ? lt : rt));
        }
        if (is_cmp) {
            if (lt != ATY_UNKNOWN && rt != ATY_UNKNOWN && lt != rt) {
                lerr(lo, e->line, e->col, "E201", "比较两侧类型不一致：%s 与 %s", ty_name(lo, lt), ty_name(lo, rt));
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
    if (is_float_ty(st)) {
        if (e->u.un.op == AU_NEG) {
            int32_t mask = new_vreg(lo);
            emit_move_imm(lo, mask, st == ATY_F32 ? (int64_t)0x80000000 : (int64_t)0x8000000000000000ull);
            emit_bin(lo, GT_OP_XOR, dst, v, mask);
            *ty = st;
            return dst;
        }
        lerr(lo, e->line, e->col, "E203", "浮点仅支持一元 -（! / ~ 需先转 bool/int）");
        *ty = ATY_UNKNOWN;
        emit_move_imm(lo, dst, 0);
        return dst;
    }
    if (st == ATY_DEC) {
        if (e->u.un.op == AU_NEG) {
            *ty = ATY_DEC;
            return call_rt1(lo, "__gt_dec_neg", v);
        }
        lerr(lo, e->line, e->col, "E203", "decimal 仅支持一元 -");
        *ty = ATY_UNKNOWN;
        emit_move_imm(lo, dst, 0);
        return dst;
    }
    if (ATY_IS_STRUCT(st) && e->u.un.op == AU_NEG) {
        StructDef *sd = struct_def_of_ty(lo, st);
        char qname[256];
        FnSig *msig;
        if (sd) {
            snprintf(qname, sizeof(qname), "%s.neg", sd->name);
            msig = find_sig(lo, qname);
            if (msig) {
                int32_t vals[1];
                uint8_t tys[1];
                vals[0] = v;
                tys[0] = st;
                return emit_call_ready(lo, msig, vals, tys, msig->nparams, ty, e->line, e->col);
            }
        }
    }
    if (st == ATY_STR || ATY_IS_STRUCT(st) || ATY_IS_ENUM(st)) {
        lerr(lo, e->line, e->col, "E203", "%s暂不支持一元运算",
             st == ATY_STR ? "字符串" : (ATY_IS_ENUM(st) ? "枚举" : "结构体"));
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
        if (st != ATY_BOOL && st != ATY_UNKNOWN) lerr(lo, e->line, e->col, "E201", "! 要求 bool，实际是 %s", ty_name(lo, st));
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

static int32_t lower_field(Lo *lo, AstExpr *e, uint8_t *ty) {
    uint8_t bt = ATY_UNKNOWN;
    int32_t base = lower_expr(lo, e->u.field.base, &bt);
    StructDef *sd = struct_def_of_ty(lo, bt);
    int fi;
    if (is_tuple_ty(bt)) {
        TupleDef *td = tuple_def_of_ty(bt);
        long idx = -1;
        uint32_t k, off = 0;
        if (e->u.field.name[0] == '_') idx = strtol(e->u.field.name + 1, NULL, 10);
        if (!td || idx < 0 || (uint32_t)idx >= td->n) {
            lerr(lo, e->line, e->col, "E102", "元组 %s 没有第 %ld 个元素", ty_name(lo, bt), idx);
            *ty = ATY_UNKNOWN;
            {
                int32_t d = new_vreg(lo);
                emit_move_imm(lo, d, 0);
                return d;
            }
        }
        for (k = 0; k < (uint32_t)idx; k++) off += ty_slots(lo, td->etys[k]);
        *ty = td->etys[idx];
        return base + (int32_t)off;
    }
    if (!sd) {
        lerr(lo, e->line, e->col, "E203", "字段访问要求结构体，实际是 %s", ty_name(lo, bt));
        *ty = ATY_UNKNOWN;
        {
            int32_t d = new_vreg(lo);
            emit_move_imm(lo, d, 0);
            return d;
        }
    }
    fi = field_index(sd, e->u.field.name);
    if (fi < 0) {
        lerr(lo, e->line, e->col, "E102", "结构体 `%s` 没有字段 `%s`", sd->name, e->u.field.name);
        *ty = ATY_UNKNOWN;
        {
            int32_t d = new_vreg(lo);
            emit_move_imm(lo, d, 0);
            return d;
        }
    }
    *ty = sd->ftypes[fi];
    return base + (int32_t)fi;
}

static int32_t lower_index(Lo *lo, AstExpr *e, uint8_t *ty) {
    uint8_t bt = ATY_UNKNOWN, it = ATY_UNKNOWN;
    int32_t base = lower_expr(lo, e->u.index.base, &bt);
    int32_t idx = lower_expr(lo, e->u.index.index, &it);
    if (bt == ATY_STR) {
        if (it != ATY_I64 && it != ATY_UNKNOWN) {
            lerr(lo, e->line, e->col, "E201", "字符串下标必须是整数，实际是 %s", ty_name(lo, it));
        }
        *ty = ATY_I64;
        return call_rt2(lo, "__gt_str_index", base, idx);
    }
    if (is_list_ty(bt) || is_set_ty(bt)) {
        if (!is_list_ty(bt) && it != ATY_I64 && it != ATY_UNKNOWN) {
            lerr(lo, e->line, e->col, "E201", "集合下标必须是整数，实际是 %s", ty_name(lo, it));
        }
        *ty = cont_elem_ty(bt);
        return call_rt2(lo, "__gt_list_get", base, idx);
    }
    if (is_map_ty(bt)) {
        uint8_t kt = map_key_ty(bt);
        if (kt != ATY_UNKNOWN && it != ATY_UNKNOWN && kt != it) {
            lerr(lo, e->line, e->col, "E202", "映射键类型应为 %s，实际是 %s", ty_name(lo, kt), ty_name(lo, it));
        }
        *ty = map_val_ty(bt);
        return call_rt2(lo, "__gt_map_get", base, idx);
    }
    lerr(lo, e->line, e->col, "E203", "不支持的类型下标：%s", ty_name(lo, bt));
    *ty = ATY_UNKNOWN;
    {
        int32_t d = new_vreg(lo);
        emit_move_imm(lo, d, 0);
        return d;
    }
}

static int32_t lower_slice(Lo *lo, AstExpr *e, uint8_t *ty) {
    uint8_t bt = ATY_UNKNOWN, lt = ATY_UNKNOWN, ht = ATY_UNKNOWN;
    int32_t base = lower_expr(lo, e->u.slice.base, &bt);
    int32_t lo_v = 0, hi_v;
    if (e->u.slice.lo) lo_v = lower_expr(lo, e->u.slice.lo, &lt);
    else {
        lo_v = new_vreg(lo);
        emit_move_imm(lo, lo_v, 0);
        lt = ATY_I64;
    }
    if (e->u.slice.hi) hi_v = lower_expr(lo, e->u.slice.hi, &ht);
    else if (bt == ATY_STR || is_list_ty(bt) || is_set_ty(bt)) {
        hi_v = call_rt1(lo, is_list_ty(bt) || is_set_ty(bt) ? "__gt_list_len" : "__gt_str_len", base);
        ht = ATY_I64;
    } else {
        hi_v = new_vreg(lo);
        emit_move_imm(lo, hi_v, 0);
        ht = ATY_I64;
    }
    if (bt == ATY_STR) {
        if ((lt != ATY_I64 && lt != ATY_UNKNOWN) || (ht != ATY_I64 && ht != ATY_UNKNOWN)) {
            lerr(lo, e->line, e->col, "E201", "切片端点必须是整数");
        }
        *ty = ATY_STR;
        return call_rt3(lo, "__gt_str_slice", base, lo_v, hi_v);
    }
    if (is_list_ty(bt) || is_set_ty(bt)) {
        uint8_t et = cont_elem_ty(bt);
        if ((lt != ATY_I64 && lt != ATY_UNKNOWN) || (ht != ATY_I64 && ht != ATY_UNKNOWN)) {
            lerr(lo, e->line, e->col, "E201", "切片端点必须是整数");
        }
        *ty = ensure_agg_ty(1, &et, 1);
        return call_rt3(lo, "__gt_list_slice", base, lo_v, hi_v);
    }
    lerr(lo, e->line, e->col, "E203", "不支持的类型切片：%s", ty_name(lo, bt));
    *ty = ATY_UNKNOWN;
    {
        int32_t d = new_vreg(lo);
        emit_move_imm(lo, d, 0);
        return d;
    }
}

/* ? 传播：Some/Ok 取载荷；None/Err 直接把当前枚举值作为函数返回值 */
static int32_t lower_tryprop(Lo *lo, AstExpr *e, uint8_t *ty) {
    uint8_t st = ATY_UNKNOWN;
    EnumDef *ed;
    int32_t v = lower_expr(lo, e->u.tryp.sub, &st);
    uint8_t ret_ty;
    ed = enum_def_of_ty(lo, st);
    if (!ed || ed->nvariants < 2) {
        lerr(lo, e->line, e->col, "E203", "? 只能用于 Option/Result，实际是 %s", ty_name(lo, st));
        *ty = ATY_UNKNOWN;
        {
            int32_t d = new_vreg(lo);
            emit_move_imm(lo, d, 0);
            return d;
        }
    }
    ret_ty = (lo->has_ret_ann && lo->ret_ty != ATY_UNKNOWN) ? lo->ret_ty : st;
    if (lo->has_ret_ann && lo->ret_ty != ATY_UNKNOWN && lo->ret_ty != st) {
        lerr(lo, e->line, e->col, "E201", "? 传播要求函数返回 %s，实际返回 %s", ty_name(lo, st),
             ty_name(lo, lo->ret_ty));
    }
    {
        int32_t z = new_vreg(lo);
        PList ok_pl;
        uint32_t ret_b, cont_b;
        memset(&ok_pl, 0, sizeof(ok_pl));
        emit_move_imm(lo, z, 0);
        /* tag == 0（Some/Ok）→ 继续；否则提前返回 */
        emit_cmp_jcc_pending(lo, v, z, GT_CC_E, &ok_pl);
        ret_b = mkblock(lo);
        gb(lo, ret_b);
        emit_exit_handlers(lo);
        emit_ret_value(lo, v, ret_ty);
        cont_b = mkblock(lo);
        plist_patch(lo, &ok_pl, cont_b);
        gb(lo, cont_b);
    }
    *ty = ed->variants[0].nparams ? ed->variants[0].ptypes[0] : ATY_UNKNOWN;
    return v + 1;
}

/* a?.b：Option 值存在时取字段并重新包装为 Some，否则 None */
static int32_t lower_optchain(Lo *lo, AstExpr *e, uint8_t *ty) {
    uint8_t bt = ATY_UNKNOWN;
    int32_t h = lower_expr(lo, e->u.optc.base, &bt);
    EnumDef *ed = enum_def_of_ty(lo, bt);
    uint8_t pt = ATY_UNKNOWN;
    StructDef *sd;
    int fi;
    int32_t out, zero;
    uint32_t k;
    PList none_pl, end_pl;
    uint32_t some_b, none_b, end_b;
    if (!ed || ed->nvariants < 2) {
        lerr(lo, e->line, e->col, "E203", "?. 只能用于 Option/Result，实际是 %s", ty_name(lo, bt));
        *ty = ATY_UNKNOWN;
        {
            int32_t d = new_vreg(lo);
            emit_move_imm(lo, d, 0);
            return d;
        }
    }
    pt = ed->variants[0].nparams ? ed->variants[0].ptypes[0] : ATY_UNKNOWN;
    sd = struct_def_of_ty(lo, pt);
    if (!sd) {
        lerr(lo, e->line, e->col, "E203", "?. 左侧载荷不是结构体（%s）", ty_name(lo, pt));
        *ty = ATY_UNKNOWN;
        {
            int32_t d = new_vreg(lo);
            emit_move_imm(lo, d, 0);
            return d;
        }
    }
    fi = field_index(sd, e->u.optc.name);
    if (fi < 0) {
        lerr(lo, e->line, e->col, "E102", "结构体 `%s` 没有字段 `%s`", sd->name, e->u.optc.name);
        *ty = ATY_UNKNOWN;
        {
            int32_t d = new_vreg(lo);
            emit_move_imm(lo, d, 0);
            return d;
        }
    }
    {
        int oi = ensure_option_ty(lo, sd->ftypes[fi]);
        int32_t nslots = oi >= 0 ? (int32_t)(1 + lo->enums[oi].max_payload) : (int32_t)(1 + ed->max_payload);
        out = alloc_fields(lo, (uint32_t)nslots);
        for (k = 0; k < (uint32_t)nslots; k++) emit_move_imm(lo, out + (int32_t)k, 0);
        emit_move_imm(lo, out, 1); /* 默认 None */
    }
    memset(&none_pl, 0, sizeof(none_pl));
    memset(&end_pl, 0, sizeof(end_pl));
    zero = new_vreg(lo);
    emit_move_imm(lo, zero, 0);
    /* tag == 0（Some）→ 取字段；否则保持 None */
    emit_cmp_jcc_pending(lo, h, zero, GT_CC_NE, &none_pl);
    some_b = mkblock(lo);
    gb(lo, some_b);
    {
        /* 载荷在 h+1，字段偏移 fi；按字段自身槽数复制 */
        int32_t field_v = h + 1 + fi;
        uint32_t fs = ty_slots(lo, sd->ftypes[fi]);
        emit_move_imm(lo, out, 0);
        for (k = 0; k < fs; k++) emit_move(lo, out + 1 + (int32_t)k, field_v + (int32_t)k);
    }
    if (!lo->cur_term) emit_jmp_pending(lo, &end_pl);
    none_b = mkblock(lo);
    plist_patch(lo, &none_pl, none_b);
    gb(lo, none_b);
    if (!lo->cur_term) emit_jmp_pending(lo, &end_pl);
    end_b = mkblock(lo);
    plist_patch(lo, &end_pl, end_b);
    gb(lo, end_b);
    *ty = (uint8_t)(ATY_ENUM_BASE + ensure_option_ty(lo, sd->ftypes[fi]));
    return out;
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
    case AX_FLOAT: {
        int32_t r = new_vreg(lo);
        g_used_floats = 1;
        emit_move_imm(lo, r, f64_to_bits(e->u.fval));
        *out_ty = ATY_F64;
        return r;
    }
    case AX_DECIMAL: {
        const char *sym = str_intern(e->u.dec, (uint32_t)strlen(e->u.dec));
        int32_t r = new_vreg(lo);
        GtOperand ops[2];
        int32_t lit;
        ops[0] = gt_op_vreg(lit = new_vreg(lo), 8);
        ops[1] = gt_op_sym(sym, 8);
        emit(lo, GT_OP_ADDR, ops, 2);
        r = call_rt1(lo, "__gt_dec_parse", lit);
        *out_ty = ATY_DEC;
        return r;
    }
    case AX_ASM: {
        /* 内联汇编：文本送入 LIR，由 C 后端在内嵌 NASM 中汇编为机器码并当函数调用 */
        const char *sym = str_intern(e->u.dec, (uint32_t)strlen(e->u.dec));
        int32_t r = new_vreg(lo);
        GtOperand ops[2];
        ops[0] = gt_op_vreg(r, 8);
        ops[1] = gt_op_sym(sym, 8);
        emit(lo, GT_OP_ASM, ops, 2);
        *out_ty = ATY_I64;
        return r;
    }
    case AX_IDENT:
        if (strcmp(e->u.ident.name, "None") == 0 && !lookup_var(lo, e->u.ident.name) &&
            !find_sig(lo, "None")) {
            int ei = find_enum_idx(lo, "Option");
            if (ei >= 0) {
                int32_t base;
                uint32_t slots = 1 + lo->enums[ei].max_payload;
                base = alloc_fields(lo, slots);
                emit_move_imm(lo, base, 1); /* None 变体 */
                emit_move_imm(lo, base + 1, 0);
                *out_ty = (uint8_t)(ATY_ENUM_BASE + ei);
                return base;
            }
        }
        if (!lookup_var(lo, e->u.ident.name)) {
            ConstDef cd;
            FnSig *s;
            if (find_const(lo, e->u.ident.name, &cd)) return lower_ident_value(lo, e, out_ty);
            s = find_sig(lo, e->u.ident.name);
            if (s) return make_fn_value(lo, s->name, s->ret, s->nparams, out_ty);
        }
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
    case AX_FIELD:
        return lower_field(lo, e, out_ty);
    case AX_STRUCTLIT:
        return lower_struct_lit(lo, e, out_ty);
    case AX_ENUMVAL:
        return lower_enum_val(lo, e, out_ty);
    case AX_MATCH:
        return lower_match(lo, e, out_ty);
    case AX_INDEX:
        return lower_index(lo, e, out_ty);
    case AX_SLICE:
        return lower_slice(lo, e, out_ty);
    case AX_TUPLE:
        return lower_tuple(lo, e, out_ty);
    case AX_TRYPROP:
        return lower_tryprop(lo, e, out_ty);
    case AX_CLOSURE:
        return lower_closure(lo, e, out_ty);
    case AX_OPTCHAIN:
        return lower_optchain(lo, e, out_ty);
    case AX_DYNBOX: {
        uint8_t it = ATY_UNKNOWN;
        int ti = find_trait_idx(e->u.dynbox.traitname);
        int32_t v = lower_expr(lo, e->u.dynbox.e, &it);
        if (ti < 0) {
            lerr(lo, e->line, e->col, "E004", "未定义的 trait `%s`", e->u.dynbox.traitname);
            *out_ty = ATY_UNKNOWN;
            return v;
        }
        *out_ty = make_dyn_ty(ti);
        return box_dyn(lo, v, it, *out_ty, e->line, e->col);
    }
    case AX_BLOCK: {
        push_scope(lo);
        {
            int32_t v = lower_block_value(lo, e->u.blk.body, e->u.blk.n, out_ty);
            pop_scope(lo);
            if (v < 0) {
                v = new_vreg(lo);
                emit_move_imm(lo, v, 0);
            }
            return v;
        }
    }
    case AX_LISTLIT:
        return lower_list_lit(lo, e, out_ty);
    case AX_COMPREH:
        return lower_compreh(lo, e, out_ty);
    case AX_RANGE: {
        uint8_t lt = ATY_UNKNOWN, ht = ATY_UNKNOWN;
        int32_t a = lower_expr(lo, e->u.rng.lo, &lt);
        int32_t b = lower_expr(lo, e->u.rng.hi, &ht);
        uint8_t et = ATY_I64;
        int32_t h = call_rt2(lo, "__gt_range2", a, b);
        *out_ty = ensure_agg_ty(1, &et, 1);
        return h;
    }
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
        if (i + 1 == n && body[i]->kind == AS_IF && body[i]->u.ifs.has_else) {
            /* 尾位置的 if/elif/else 视为表达式（文档 9.10） */
            AstExpr tmp;
            AstBranch br;
            AstStmt *s = body[i];
            memset(&tmp, 0, sizeof(tmp));
            memset(&br, 0, sizeof(br));
            br.cond = s->u.ifs.cond;
            br.body = s->u.ifs.body;
            br.nbody = s->u.ifs.nbody;
            tmp.kind = AX_IF;
            tmp.line = s->line;
            tmp.col = s->col;
            tmp.u.ifx.nbranch = 1;
            tmp.u.ifx.branches = &br;
            tmp.u.ifx.else_body = s->u.ifs.else_body;
            tmp.u.ifx.nelse = s->u.ifs.nelse;
            tmp.u.ifx.has_else = 1;
            return lower_if_expr(lo, &tmp, ty);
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
        lerr(lo, s->u.ifs.cond->line, s->u.ifs.cond->col, "E205", "if 条件必须是 bool，实际是 %s", ty_name(lo, ct));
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
             ty_name(lo, ct));
    }
    level = lo->nloops;
    memset(&lo->pl_brk[level], 0, sizeof(PList));
    memset(&lo->pl_cont[level], 0, sizeof(PList));
    lo->loop_label[level] = s->u.whiles.label;
    body_b = mkblock(lo);
    emit_jcc_pending(lo, GT_CC_E, c, &lo->pl_brk[level]); /* 假 → 结束 */
    gb(lo, body_b);
    lo->nloops = level + 1;
    lower_body(lo, s->u.whiles.body, s->u.whiles.nbody, 1);
    lo->nloops = level;
    lo->loop_label[level] = NULL;
    if (!lo->cur_term) emit_jmp(lo, cond_b);
    end_b = mkblock(lo);
    plist_patch(lo, &lo->pl_brk[level], end_b);
    gb(lo, end_b);
}

static void lower_dowhile(Lo *lo, AstStmt *s) {
    uint32_t body_b, cond_b, end_b;
    int level;
    body_b = mkblock(lo);
    cond_b = mkblock(lo);
    emit_jmp(lo, body_b);
    gb(lo, body_b);
    level = lo->nloops;
    memset(&lo->pl_brk[level], 0, sizeof(PList));
    memset(&lo->pl_cont[level], 0, sizeof(PList));
    lo->loop_label[level] = NULL;
    lo->nloops = level + 1;
    lower_body(lo, s->u.dowhile.body, s->u.dowhile.nbody, 1);
    lo->nloops = level;
    if (!lo->cur_term) emit_jmp_pending(lo, &lo->pl_cont[level]);
    plist_patch(lo, &lo->pl_cont[level], cond_b);
    gb(lo, cond_b);
    {
        uint8_t ct = ATY_UNKNOWN;
        int32_t c = lower_expr(lo, s->u.dowhile.cond, &ct);
        GtOperand cmp[2], jcc[2];
        if (ct != ATY_BOOL && ct != ATY_UNKNOWN) {
            lerr(lo, s->u.dowhile.cond->line, s->u.dowhile.cond->col, "E205",
                 "do-while 条件必须是 bool，实际是 %s", ty_name(lo, ct));
        }
        cmp[0] = gt_op_vreg(c, 8);
        cmp[1] = gt_op_imm(0, 8);
        emit(lo, GT_OP_CMP, cmp, 2);
        jcc[0] = gt_op_imm((int64_t)GT_CC_NE, 8);
        jcc[1] = gt_op_label(body_b);
        emit(lo, GT_OP_JCC, jcc, 2);
        lo->cur_term = 1;
    }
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
    lo->loop_label[level] = NULL;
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

/* for v in 容器：list/set 遍历元素，map 遍历键，str 遍历字节 */
static void lower_foreach(Lo *lo, AstStmt *s) {
    uint8_t it = ATY_UNKNOWN;
    int32_t src = lower_expr(lo, s->u.fors.lo, &it);
    const char *lenfn = NULL, *getfn = NULL;
    uint8_t et = ATY_UNKNOWN;
    int32_t n, i_v, slot;
    uint32_t cond_b, body_b, step_b, else_b, end_b;
    PList normal_pl;
    int level;

    if (it == ATY_STR) {
        lenfn = "__gt_str_len";
        getfn = "__gt_str_index";
        et = ATY_I64;
    } else if (is_list_ty(it)) {
        lenfn = "__gt_list_len";
        getfn = "__gt_list_get";
        et = cont_elem_ty(it);
    } else if (is_set_ty(it)) {
        lenfn = "__gt_set_len";
        getfn = "__gt_set_at";
        et = cont_elem_ty(it);
    } else if (is_map_ty(it)) {
        lenfn = "__gt_map_len";
        getfn = "__gt_map_key_at";
        et = map_key_ty(it);
    } else {
        lerr(lo, s->line, s->col, "E205", "不可遍历的类型：%s", ty_name(lo, it));
        return;
    }
    if (et != ATY_UNKNOWN && is_multi_ty(et)) {
        lerr(lo, s->line, s->col, "E203", "容器元素暂不支持聚合类型（%s）", ty_name(lo, et));
        et = ATY_I64;
    }
    memset(&normal_pl, 0, sizeof(normal_pl));
    push_scope(lo);
    n = call_rt1(lo, lenfn, src);
    i_v = new_vreg(lo);
    emit_move_imm(lo, i_v, 0);
    slot = new_vreg(lo);
    declare_var(lo, s->u.fors.var, slot, et == ATY_UNKNOWN ? ATY_I64 : et, 1);
    cond_b = mkblock(lo);
    body_b = mkblock(lo);
    emit_jmp(lo, cond_b);
    gb(lo, cond_b);
    level = lo->nloops;
    memset(&lo->pl_brk[level], 0, sizeof(PList));
    memset(&lo->pl_cont[level], 0, sizeof(PList));
    lo->loop_label[level] = s->u.fors.label;
    {
        emit_cmp_jcc_pending(lo, i_v, n, GT_CC_GE, &normal_pl);
    }
    gb(lo, body_b);
    emit_move(lo, slot, call_rt2(lo, getfn, src, i_v));
    lo->nloops = level + 1;
    {
        uint32_t k;
        for (k = 0; k < s->u.fors.nbody; k++) {
            if (lo->cur_term) break;
            lower_stmt(lo, s->u.fors.body[k]);
        }
    }
    lo->nloops = level;
    lo->loop_label[level] = NULL;
    if (!lo->cur_term) emit_jmp_pending(lo, &lo->pl_cont[level]);
    step_b = mkblock(lo);
    else_b = mkblock(lo);
    end_b = mkblock(lo);
    plist_patch(lo, &lo->pl_cont[level], step_b);
    plist_patch(lo, &lo->pl_brk[level], end_b);
    plist_patch(lo, &normal_pl, else_b);
    gb(lo, step_b);
    {
        int32_t one = new_vreg(lo);
        emit_move_imm(lo, one, 1);
        emit_bin(lo, GT_OP_ADD, i_v, i_v, one);
        emit_jmp(lo, cond_b);
    }
    gb(lo, else_b);
    lower_body(lo, s->u.fors.else_body, s->u.fors.nelse, 1);
    if (!lo->cur_term) emit_jmp(lo, end_b);
    gb(lo, end_b);
    pop_scope(lo);
}

static void lower_for(Lo *lo, AstStmt *s) {
    if (!s->u.fors.hi) {
        lower_foreach(lo, s);
        return;
    }
    uint8_t lt = ATY_UNKNOWN, ht = ATY_UNKNOWN;
    int32_t lo_v = lower_expr(lo, s->u.fors.lo, &lt);
    int32_t hi_v = lower_expr(lo, s->u.fors.hi, &ht);
    int32_t i_v = new_vreg(lo);
    uint32_t cond_b, body_b, step_b, else_b, end_b;
    PList normal_pl;
    int level;
    (void)lt;
    (void)ht;
    memset(&normal_pl, 0, sizeof(normal_pl));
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
    lo->loop_label[level] = s->u.fors.label;
    /* 正常走完 → else 分支；break → 结束 */
    emit_cmp_jcc_pending(lo, i_v, hi_v, GT_CC_GE, &normal_pl);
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
    lo->loop_label[level] = NULL;
    if (!lo->cur_term) emit_jmp_pending(lo, &lo->pl_cont[level]);
    step_b = mkblock(lo);
    else_b = mkblock(lo);
    end_b = mkblock(lo);
    plist_patch(lo, &lo->pl_cont[level], step_b);
    plist_patch(lo, &lo->pl_brk[level], end_b);
    plist_patch(lo, &normal_pl, else_b);
    gb(lo, step_b);
    {
        int32_t one = new_vreg(lo);
        emit_move_imm(lo, one, 1);
        emit_bin(lo, GT_OP_ADD, i_v, i_v, one);
        emit_jmp(lo, cond_b);
    }
    gb(lo, else_b);
    lower_body(lo, s->u.fors.else_body, s->u.fors.nelse, 1);
    if (!lo->cur_term) emit_jmp(lo, end_b);
    gb(lo, end_b);
    pop_scope(lo);
}

static void lower_field_assign(Lo *lo, AstStmt *s) {
    Var *v = lookup_var(lo, s->u.assign.name);
    StructDef *sd;
    uint8_t ft = ATY_UNKNOWN, vt = ATY_UNKNOWN;
    int fi;
    int32_t slot, val;
    if (!v) {
        lerr(lo, s->line, s->col, "E101", "未定义的变量 `%s`", s->u.assign.name);
        return;
    }
    sd = struct_def_of_ty(lo, v->ty);
    if (!sd) {
        lerr(lo, s->line, s->col, "E203", "字段赋值要求结构体变量 `%s`，实际是 %s", s->u.assign.name,
             ty_name(lo, v->ty));
        return;
    }
    fi = field_index(sd, s->u.assign.field);
    if (fi < 0) {
        lerr(lo, s->line, s->col, "E102", "结构体 `%s` 没有字段 `%s`", sd->name, s->u.assign.field);
        return;
    }
    if (!v->mut) {
        lerr(lo, s->line, s->col, "E204", "不可变变量 `%s` 不能赋值", s->u.assign.name);
        return;
    }
    slot = v->vreg + (int32_t)fi;
    ft = sd->ftypes[fi];
    if (s->u.assign.inc != 0) {
        int32_t one = new_vreg(lo);
        int32_t t = new_vreg(lo);
        if (ft != ATY_I64 && ft != ATY_UNKNOWN) {
            lerr(lo, s->line, s->col, "E203", "字段 `%s.%s` 不是整数，不能自增/自减", sd->name, sd->fnames[fi]);
            return;
        }
        emit_move_imm(lo, one, 1);
        emit_bin(lo, s->u.assign.inc == 1 ? GT_OP_ADD : GT_OP_SUB, t, slot, one);
        emit_move(lo, slot, t);
        return;
    }
    val = lower_expr(lo, s->u.assign.value, &vt);
    if (vt != ATY_UNKNOWN && vt != ft) {
        int ok = 0;
        int32_t cv = coerce_num(lo, val, vt, ft, &ok);
        if (ok) {
            val = cv;
            vt = ft;
        } else {
            lerr(lo, s->line, s->col, "E202", "字段 `%s.%s` 期望 %s，实际是 %s", sd->name, sd->fnames[fi],
                 ty_name(lo, ft), ty_name(lo, vt));
            return;
        }
    }
    if (s->u.assign.op == GT_TK_ASSIGN) {
        emit_move(lo, slot, val);
    } else if (is_float_ty(ft)) {
        const char *sym = NULL;
        int32_t t;
        switch ((GtTok)s->u.assign.op) {
        case GT_TK_PLUSEQ: sym = float_bin_sym(ft, AB_ADD); break;
        case GT_TK_MINUSEQ: sym = float_bin_sym(ft, AB_SUB); break;
        case GT_TK_STAREQ: sym = float_bin_sym(ft, AB_MUL); break;
        case GT_TK_SLASHEQ: sym = float_bin_sym(ft, AB_DIV); break;
        default:
            lerr(lo, s->line, s->col, "E203", "浮点字段复合赋值仅支持 += -= *= /=");
            return;
        }
        t = call_rt2(lo, sym, slot, val);
        emit_move(lo, slot, t);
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
        emit_bin(lo, op, t, slot, val);
        emit_move(lo, slot, t);
    }
}

/* 把值 val（类型 vt）赋给变量 name；未定义时自动声明（文档 5.1） */
static void assign_var_from(Lo *lo, const char *name, uint16_t line, uint16_t col, int32_t val, uint8_t vt) {
    Var *v = lookup_var(lo, name);
    if (!v) {
        if (is_multi_ty(vt)) {
            uint32_t i, slots = ty_slots(lo, vt);
            int32_t nv = alloc_fields(lo, slots);
            for (i = 0; i < slots; i++) emit_move(lo, nv + (int32_t)i, val + (int32_t)i);
            declare_var(lo, name, nv, vt, 1);
            return;
        }
        {
            int32_t nv = new_vreg(lo);
            emit_move(lo, nv, val);
            declare_var(lo, name, nv, vt == ATY_UNKNOWN ? ATY_I64 : vt, 1);
        }
        return;
    }
    if (!v->mut) {
        lerr(lo, line, col, "E204", "不可变变量 `%s` 不能赋值", name);
        return;
    }
    if (is_dyn_ty(v->ty) && ATY_IS_STRUCT(vt)) {
        val = box_dyn(lo, val, vt, v->ty, line, col);
        vt = v->ty;
    }
    if (is_multi_ty(v->ty)) {
        uint32_t i, slots = ty_slots(lo, v->ty);
        uint32_t sslots = vt != ATY_UNKNOWN ? ty_slots(lo, vt) : slots;
        if (vt != ATY_UNKNOWN && vt != v->ty && !enum_family_compat(lo, v->ty, vt)) {
            lerr(lo, line, col, "E202", "赋值类型不兼容：%s ← %s", ty_name(lo, v->ty), ty_name(lo, vt));
            return;
        }
        for (i = 0; i < slots; i++) {
            if (i < sslots) emit_move(lo, v->vreg + (int32_t)i, val + (int32_t)i);
            else emit_move_imm(lo, v->vreg + (int32_t)i, 0);
        }
        return;
    }
    if (v->ty != ATY_UNKNOWN && vt != ATY_UNKNOWN && v->ty != vt && !closure_compat(v->ty, vt) &&
        !enum_family_compat(lo, v->ty, vt)) {
        int ok = 0;
        int32_t cv = coerce_num(lo, val, vt, v->ty, &ok);
        if (ok) {
            val = cv;
            vt = v->ty;
        } else {
            lerr(lo, line, col, "E202", "赋值类型不兼容：%s ← %s", ty_name(lo, v->ty), ty_name(lo, vt));
            return;
        }
    }
    emit_move(lo, v->vreg, val);
}

/* a[i] = v / a[i] += v：list/set 按下标写，map 按键写 */
static void lower_index_assign(Lo *lo, AstStmt *s) {
    Var *v = lookup_var(lo, s->u.assign.name);
    uint8_t ct = ATY_UNKNOWN, it = ATY_UNKNOWN, vt = ATY_UNKNOWN;
    int32_t h, idx, val;
    if (!v) {
        lerr(lo, s->line, s->col, "E101", "未定义的变量 `%s`", s->u.assign.name);
        return;
    }
    ct = v->ty;
    if (!is_list_ty(ct) && !is_set_ty(ct) && !is_map_ty(ct)) {
        lerr(lo, s->line, s->col, "E203", "下标赋值要求 list/set/map 变量，实际是 %s", ty_name(lo, ct));
        return;
    }
    h = v->vreg;
    idx = lower_expr(lo, s->u.assign.index, &it);
    if (is_map_ty(ct) && map_key_ty(ct) != ATY_UNKNOWN && it != ATY_UNKNOWN &&
        map_key_ty(ct) != it) {
        int ok = 0;
        int32_t cv = coerce_num(lo, idx, it, map_key_ty(ct), &ok);
        if (!ok) {
            lerr(lo, s->line, s->col, "E202", "映射键应为 %s，实际是 %s", ty_name(lo, map_key_ty(ct)),
                 ty_name(lo, it));
            return;
        }
        idx = cv;
    }
    val = lower_expr(lo, s->u.assign.value, &vt);
    if (is_map_ty(ct)) {
        uint8_t kt = map_key_ty(ct), mt = map_val_ty(ct);
        if (kt == ATY_UNKNOWN || mt == ATY_UNKNOWN) {
            uint8_t et[2];
            et[0] = kt == ATY_UNKNOWN ? (it == ATY_UNKNOWN ? ATY_I64 : it) : kt;
            et[1] = mt == ATY_UNKNOWN ? (vt == ATY_UNKNOWN ? ATY_I64 : vt) : mt;
            v->ty = ensure_agg_ty(3, et, 2);
            ct = v->ty;
        }
    } else if ((is_list_ty(ct) || is_set_ty(ct)) && cont_elem_ty(ct) == ATY_UNKNOWN && vt != ATY_UNKNOWN) {
        uint8_t et = vt;
        uint8_t kind = is_set_ty(ct) ? 2 : 1;
        v->ty = ensure_agg_ty(kind, &et, 1);
        ct = v->ty;
    }
    if (is_map_ty(ct)) {
        uint8_t want = map_val_ty(ct);
        if (s->u.assign.op != GT_TK_ASSIGN) {
            int32_t cur = call_rt2(lo, "__gt_map_get", h, idx);
            GtOp op = GT_OP_ADD;
            int32_t t;
            if (want != ATY_UNKNOWN && vt != ATY_UNKNOWN && want != vt) {
                int ok = 0;
                val = coerce_num(lo, val, vt, want, &ok);
                if (!ok) {
                    lerr(lo, s->line, s->col, "E202", "映射值类型不匹配");
                    return;
                }
            }
            switch ((GtTok)s->u.assign.op) {
            case GT_TK_PLUSEQ: op = GT_OP_ADD; break;
            case GT_TK_MINUSEQ: op = GT_OP_SUB; break;
            case GT_TK_STAREQ: op = GT_OP_MUL; break;
            case GT_TK_SLASHEQ: op = GT_OP_DIV; break;
            case GT_TK_PERCENTEQ: op = GT_OP_MOD; break;
            default: op = GT_OP_ADD; break;
            }
            t = new_vreg(lo);
            emit_bin(lo, op, t, cur, val);
            val = t;
        }
        call_rt3(lo, "__gt_map_insert", h, idx, val);
        return;
    }
    /* list/set：按下标写 */
    if (s->u.assign.op != GT_TK_ASSIGN) {
        uint8_t et = cont_elem_ty(ct);
        int32_t cur = call_rt2(lo, "__gt_list_get", h, idx);
        GtOp op = GT_OP_ADD;
        int32_t t;
        if (et != ATY_UNKNOWN && vt != ATY_UNKNOWN && et != vt) {
            int ok = 0;
            val = coerce_num(lo, val, vt, et, &ok);
            if (!ok) {
                lerr(lo, s->line, s->col, "E202", "容器元素类型不匹配");
                return;
            }
        }
        switch ((GtTok)s->u.assign.op) {
        case GT_TK_PLUSEQ: op = GT_OP_ADD; break;
        case GT_TK_MINUSEQ: op = GT_OP_SUB; break;
        case GT_TK_STAREQ: op = GT_OP_MUL; break;
        case GT_TK_SLASHEQ: op = GT_OP_DIV; break;
        case GT_TK_PERCENTEQ: op = GT_OP_MOD; break;
        default: op = GT_OP_ADD; break;
        }
        t = new_vreg(lo);
        emit_bin(lo, op, t, cur, val);
        val = t;
    } else {
        uint8_t et = cont_elem_ty(ct);
        val = cont_coerce(lo, ct, val, vt, s->u.assign.value);
        (void)et;
    }
    call_rt3(lo, "__gt_list_set", h, idx, val);
}

static void lower_assign(Lo *lo, AstStmt *s) {
    Var *v = lookup_var(lo, s->u.assign.name);
    uint8_t vt = ATY_UNKNOWN;
    int32_t val;
    if (s->u.assign.index) {
        lower_index_assign(lo, s);
        return;
    }
    if (s->u.assign.field) {
        lower_field_assign(lo, s);
        return;
    }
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
    if (s->u.assign.op == GT_TK_ASSIGN) {
        assign_var_from(lo, s->u.assign.name, s->line, s->col, val, vt);
        return;
    }
    if (!v) {
        lerr(lo, s->line, s->col, "E101", "未定义的变量 `%s`", s->u.assign.name);
        return;
    }
    if (!v->mut) {
        lerr(lo, s->line, s->col, "E204", "不可变变量 `%s` 不能赋值", s->u.assign.name);
        return;
    }
    if (is_float_ty(v->ty)) {
        const char *sym = NULL;
        int ok = 1;
        int32_t t;
        val = coerce_num(lo, val, vt, v->ty, &ok);
        if (!ok) {
            lerr(lo, s->line, s->col, "E202", "浮点复合赋值类型不兼容：%s ← %s", ty_name(lo, v->ty),
                 ty_name(lo, vt));
            return;
        }
        switch ((GtTok)s->u.assign.op) {
        case GT_TK_PLUSEQ: sym = float_bin_sym(v->ty, AB_ADD); break;
        case GT_TK_MINUSEQ: sym = float_bin_sym(v->ty, AB_SUB); break;
        case GT_TK_STAREQ: sym = float_bin_sym(v->ty, AB_MUL); break;
        case GT_TK_SLASHEQ: sym = float_bin_sym(v->ty, AB_DIV); break;
        default:
            lerr(lo, s->line, s->col, "E203", "浮点复合赋值仅支持 += -= *= /=");
            return;
        }
        t = call_rt2(lo, sym, v->vreg, val);
        emit_move(lo, v->vreg, t);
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
    uint8_t decl = s->u.let.has_ty
                       ? resolve_type(lo, s->u.let.ty, s->u.let.tyname, s->line, s->col)
                       : ATY_UNKNOWN;
    int32_t v = lower_expr(lo, s->u.let.init, &init_ty);
    uint8_t ty = decl != ATY_UNKNOWN ? decl : (init_ty != ATY_UNKNOWN ? init_ty : ATY_I64);
    if (decl != ATY_UNKNOWN && init_ty != ATY_UNKNOWN && decl != init_ty && !closure_compat(decl, init_ty) &&
        !enum_family_compat(lo, decl, init_ty) && !(is_dyn_ty(decl) && ATY_IS_STRUCT(init_ty))) {
        int ok = 0;
        int32_t cv = coerce_num(lo, v, init_ty, decl, &ok);
        if (ok) {
            v = cv;
            init_ty = decl;
        } else {
            lerr(lo, s->line, s->col, "E202", "变量 `%s` 声明为 %s，初始值是 %s", s->u.let.name,
                 ty_name(lo, decl), ty_name(lo, init_ty));
        }
    }
    if (is_dyn_ty(decl) && ATY_IS_STRUCT(init_ty)) {
        v = box_dyn(lo, v, init_ty, decl, s->line, s->col);
        init_ty = decl;
    }
    if (decl == ATY_VOID || init_ty == ATY_VOID) {
        lerr(lo, s->line, s->col, "E201", "变量 `%s` 不能是 void", s->u.let.name);
    }
    if (is_multi_ty(ty)) {
        uint32_t i, slots = ty_slots(lo, ty);
        uint32_t sslots = init_ty != ATY_UNKNOWN ? ty_slots(lo, init_ty) : 0;
        int32_t nv = alloc_fields(lo, slots);
        if (init_ty == ty) {
            for (i = 0; i < slots; i++) emit_move(lo, nv + (int32_t)i, v + (int32_t)i);
        } else if (enum_family_compat(lo, ty, init_ty)) {
            for (i = 0; i < slots; i++) {
                if (i < sslots) emit_move(lo, nv + (int32_t)i, v + (int32_t)i);
                else emit_move_imm(lo, nv + (int32_t)i, 0);
            }
        } else {
            emit_default_value(lo, nv, ty);
        }
        declare_var(lo, s->u.let.name, nv, ty, s->u.let.is_const ? 0 : (s->u.let.mut ? 1 : 0));
        return;
    }
    {
        int32_t nv = new_vreg(lo);
        emit_move(lo, nv, v);
        declare_var(lo, s->u.let.name, nv, ty, s->u.let.is_const ? 0 : (s->u.let.mut ? 1 : 0));
    }
}

/* let (a, b) = expr：元素按槽位绑定为独立变量 */
static void lower_lettup(Lo *lo, AstStmt *s) {
    uint8_t it = ATY_UNKNOWN;
    TupleDef *td;
    int32_t v = lower_expr(lo, s->u.lettup.init, &it);
    uint32_t i, off = 0;
    td = tuple_def_of_ty(it);
    if (!td) {
        lerr(lo, s->line, s->col, "E202", "元组解构要求元组值，实际是 %s", ty_name(lo, it));
        return;
    }
    if (td->n != s->u.lettup.nnames) {
        lerr(lo, s->line, s->col, "E202", "元组有 %u 个元素，解构了 %u 个名字", (unsigned)td->n,
             (unsigned)s->u.lettup.nnames);
        return;
    }
    for (i = 0; i < td->n; i++) {
        declare_var(lo, s->u.lettup.names[i], v + (int32_t)off, td->etys[i], s->u.lettup.mut);
        off += ty_slots(lo, td->etys[i]);
    }
}

/* a, b = b, a / x, y, z = f()：先求值全部右值，再逐个赋值 */
static void lower_multi(Lo *lo, AstStmt *s) {
    uint32_t i, n = s->u.multi.nnames;
    uint8_t *vtys = (uint8_t *)gt_xcalloc(n ? n : 1, 1);
    int32_t *vals = (int32_t *)gt_xmalloc(sizeof(int32_t) * (n ? n : 1));
    int ok = 1;
    if (s->u.multi.nvals == 1) {
        uint8_t t = ATY_UNKNOWN;
        int32_t v = lower_expr(lo, s->u.multi.vals[0], &t);
        TupleDef *td = tuple_def_of_ty(t);
        uint32_t k, off = 0;
        if (!td) {
            if (n != 1) {
                lerr(lo, s->line, s->col, "E202", "多重赋值右侧是单个 %s，无法展开为 %u 个变量", ty_name(lo, t),
                     (unsigned)n);
                ok = 0;
            } else {
                vtys[0] = t;
                vals[0] = v;
            }
        } else if (td->n != n) {
            lerr(lo, s->line, s->col, "E202", "元组有 %u 个元素，左侧有 %u 个变量", (unsigned)td->n, (unsigned)n);
            ok = 0;
        } else {
            for (k = 0; k < n; k++) {
                vtys[k] = td->etys[k];
                vals[k] = v + (int32_t)off;
                off += ty_slots(lo, td->etys[k]);
            }
        }
    } else if (s->u.multi.nvals != n) {
        lerr(lo, s->line, s->col, "E202", "多重赋值两侧数量不一致：%u 个变量，%u 个值", (unsigned)n,
             (unsigned)s->u.multi.nvals);
        ok = 0;
    } else {
        for (i = 0; i < n; i++) vals[i] = lower_expr(lo, s->u.multi.vals[i], &vtys[i]);
    }
    if (ok) {
        /* 先把所有右值复制到临时槽，保证 a, b = b, a 这类交换正确 */
        for (i = 0; i < n; i++) {
            uint32_t slots = ty_slots(lo, vtys[i] == ATY_UNKNOWN ? ATY_I64 : vtys[i]), k;
            int32_t nv = alloc_fields(lo, slots);
            for (k = 0; k < slots; k++) emit_move(lo, nv + (int32_t)k, vals[i] + (int32_t)k);
            vals[i] = nv;
        }
        for (i = 0; i < n; i++) assign_var_from(lo, s->u.multi.names[i], s->line, s->col, vals[i], vtys[i]);
    }
    free(vtys);
    free(vals);
}

/* try { } expt e { } fily { }：throw 记录跳转点，body 结束（或抛错）后统一进入
 * handler/fily。块按执行顺序延迟创建，避免破坏 fallthrough 布局。 */
static void lower_try(Lo *lo, AstStmt *s) {
    uint32_t body_b, handler_b = 0, fily_b = 0, end_b;
    uint32_t after_b;
    int32_t thrown = new_vreg(lo);
    int level = lo->ntrys;
    PList body_end, fily_end;
    memset(&body_end, 0, sizeof(body_end));
    memset(&fily_end, 0, sizeof(fily_end));
    body_b = mkblock(lo);
    emit_jmp(lo, body_b);
    gb(lo, body_b);
    if (s->u.tryx.has_expt && level < 32) {
        memset(&lo->trys[level].throws, 0, sizeof(PList));
        lo->trys[level].thrown = thrown;
        lo->ntrys = level + 1;
    }
    if (s->u.tryx.has_fily && lo->nfilys < 32) {
        lo->filys[lo->nfilys].body = s->u.tryx.fily_body;
        lo->filys[lo->nfilys].n = s->u.tryx.nfily;
        lo->nfilys++;
        lower_body(lo, s->u.tryx.body, s->u.tryx.nbody, 1);
        lo->nfilys--;
    } else {
        lower_body(lo, s->u.tryx.body, s->u.tryx.nbody, 1);
    }
    lo->ntrys = level;
    if (!lo->cur_term) emit_jmp_pending(lo, &body_end);
    if (s->u.tryx.has_expt) {
        handler_b = mkblock(lo);
        plist_patch(lo, &lo->trys[level].throws, handler_b);
        gb(lo, handler_b);
        push_scope(lo);
        if (s->u.tryx.bind) declare_var(lo, s->u.tryx.bind, thrown, ATY_STR, 0);
        if (s->u.tryx.has_fily && lo->nfilys < 32) {
            lo->filys[lo->nfilys].body = s->u.tryx.fily_body;
            lo->filys[lo->nfilys].n = s->u.tryx.nfily;
            lo->nfilys++;
            lower_body(lo, s->u.tryx.expt_body, s->u.tryx.nexpt, 0);
            lo->nfilys--;
        } else {
            lower_body(lo, s->u.tryx.expt_body, s->u.tryx.nexpt, 0);
        }
        pop_scope(lo);
        if (!lo->cur_term) emit_jmp_pending(lo, &body_end);
    }
    if (s->u.tryx.has_fily) {
        fily_b = mkblock(lo);
        plist_patch(lo, &body_end, fily_b);
        gb(lo, fily_b);
        lower_body(lo, s->u.tryx.fily_body, s->u.tryx.nfily, 1);
        if (!lo->cur_term) emit_jmp_pending(lo, &fily_end);
    }
    end_b = mkblock(lo);
    if (s->u.tryx.has_fily) {
        plist_patch(lo, &fily_end, end_b);
    } else {
        plist_patch(lo, &body_end, end_b);
    }
    after_b = end_b;
    (void)after_b;
    gb(lo, end_b);
}

/* throw：值统一转成 str 后跳到最近的 expt 处理块 */
static void lower_throw(Lo *lo, AstStmt *s) {
    uint8_t t = ATY_UNKNOWN;
    int32_t v = lower_expr(lo, s->u.throwx, &t);
    if (t != ATY_STR) {
        if (t == ATY_I64) v = call_rt1(lo, "__gt_int_str", v);
        else if (t == ATY_F64) {
            g_used_floats = 1;
            v = call_rt1(lo, "__gt_f64_str", v);
        } else if (t == ATY_F32) {
            g_used_floats = 1;
            v = call_rt1(lo, "__gt_f32_str", v);
        } else if (t == ATY_BOOL) {
            v = call_rt1(lo, "__gt_bool_str", v);
        } else if (t != ATY_UNKNOWN) {
            lerr(lo, s->line, s->col, "E203", "throw 的值需要可转换为 str，实际是 %s", ty_name(lo, t));
        }
    }
    if (lo->ntrys == 0) {
        lerr(lo, s->line, s->col, "E303", "throw 必须位于 try 块内");
        return;
    }
    emit_move(lo, lo->trys[lo->ntrys - 1].thrown, v);
    emit_jmp_pending(lo, &lo->trys[lo->ntrys - 1].throws);
}

static void lower_stmt(Lo *lo, AstStmt *s) {
    if (!s || lo->cur_term) return;
    switch ((AstStmtKind)s->kind) {
    case AS_LET:
    case AS_CONST:
        lower_let(lo, s);
        break;
    case AS_LETTUP:
        lower_lettup(lo, s);
        break;
    case AS_MULTI:
        lower_multi(lo, s);
        break;
    case AS_DEFER:
        if (lo->ndefers == lo->capdefers) {
            lo->capdefers = lo->capdefers ? lo->capdefers * 2 : 4;
            lo->defers = (AstExpr **)gt_xrealloc(lo->defers, sizeof(AstExpr *) * lo->capdefers);
        }
        lo->defers[lo->ndefers++] = s->u.deferx;
        break;
    case AS_TRY:
        lower_try(lo, s);
        break;
    case AS_THROW:
        lower_throw(lo, s);
        break;
    case AS_ASSIGN:
        lower_assign(lo, s);
        break;
    case AS_IF:
        lower_if_stmt(lo, s);
        break;
    case AS_IFLET:
        lower_iflet(lo, s);
        break;
    case AS_WHILE:
        lower_while(lo, s);
        break;
    case AS_WHILELET:
        lower_whilelet(lo, s);
        break;
    case AS_DOWHILE:
        lower_dowhile(lo, s);
        break;
    case AS_LOOP:
        lower_loop(lo, s);
        break;
    case AS_FOR:
        lower_for(lo, s);
        break;
    case AS_BREAK:
    case AS_CONTINUE: {
        int level = -1;
        int i;
        if (s->u.jump.label) {
            for (i = lo->nloops; i > 0; i--) {
                if (lo->loop_label[i - 1] && strcmp(lo->loop_label[i - 1], s->u.jump.label) == 0) {
                    level = i - 1;
                    break;
                }
            }
            if (level < 0) {
                lerr(lo, s->line, s->col, "E303", "未找到标签 `%s` 对应的循环", s->u.jump.label);
                break;
            }
        } else {
            if (lo->nloops == 0) {
                lerr(lo, s->line, s->col, "E303", "%s 出现在循环外",
                     s->kind == AS_BREAK ? "break" : "continue");
                break;
            }
            level = lo->nloops - 1;
        }
        emit_jmp_pending(lo, s->kind == AS_BREAK ? &lo->pl_brk[level] : &lo->pl_cont[level]);
        break;
    }
    case AS_RETURN: {
        uint8_t vt = ATY_UNKNOWN;
        int32_t v = -1;
        if (s->u.ret.has) {
            v = lower_expr(lo, s->u.ret.value, &vt);
            if (lo->has_ret_ann && lo->ret_ty != ATY_VOID && lo->ret_ty != ATY_UNKNOWN && vt != ATY_UNKNOWN &&
                vt != lo->ret_ty && !closure_compat(vt, lo->ret_ty) &&
                !enum_family_compat(lo, vt, lo->ret_ty) && !(is_dyn_ty(lo->ret_ty) && ATY_IS_STRUCT(vt))) {
                int ok = 0;
                int32_t cv = coerce_num(lo, v, vt, lo->ret_ty, &ok);
                if (ok) {
                    v = cv;
                    vt = lo->ret_ty;
                } else {
                    lerr(lo, s->line, s->col, "E201", "返回值类型应为 %s，实际是 %s", ty_name(lo, lo->ret_ty),
                         ty_name(lo, vt));
                }
            } else if (lo->has_ret_ann && lo->ret_ty != ATY_UNKNOWN && vt != lo->ret_ty && vt != ATY_UNKNOWN &&
                       enum_family_compat(lo, vt, lo->ret_ty)) {
                v = widen_slots(lo, v, vt, lo->ret_ty);
                vt = lo->ret_ty;
            }
            if (lo->has_ret_ann && is_dyn_ty(lo->ret_ty) && ATY_IS_STRUCT(vt)) {
                v = box_dyn(lo, v, vt, lo->ret_ty, s->line, s->col);
                vt = lo->ret_ty;
            }
        }
        emit_exit_handlers(lo);
        emit_ret_value(lo, v, lo->has_ret_ann ? lo->ret_ty : ATY_I64);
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
    case AS_ASM: {
        /* 语句形式的内联汇编：结果被丢弃 */
        const char *sym = str_intern(s->u.asmtext, (uint32_t)strlen(s->u.asmtext));
        GtOperand ops[2];
        ops[0] = gt_op_vreg(new_vreg(lo), 8);
        ops[1] = gt_op_sym(sym, 8);
        emit(lo, GT_OP_ASM, ops, 2);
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
    lo.ret_ty = af->has_ret ? resolve_type(&lo, af->ret_ty, af->ret_tyname, af->line, 1) : ATY_I64;
    lo.has_ret_ann = af->has_ret;
    lo.in_func = 1;
    lo.defers = NULL;
    lo.ndefers = lo.capdefers = 0;

    push_scope(&lo);
    for (i = 0; i < af->nparams; i++) {
        uint8_t pt = af->params[i].has_ty
                         ? resolve_type(&lo, af->params[i].ty, af->params[i].tyname, af->params[i].line, 1)
                         : ATY_UNKNOWN;
        int32_t v = new_vreg(&lo);
        GtOperand ops[2];
        ops[0] = gt_op_vreg(v, 8);
        ops[1] = gt_op_imm((int64_t)i, 8);
        emit(&lo, GT_OP_ARG, ops, 2);
        if (pt == ATY_VOID) {
            lerr(&lo, af->params[i].line, 1, "E201", "参数 `%s` 不能是 void", af->params[i].name);
            pt = ATY_I64;
        }
        if (is_multi_ty(pt)) {
            /* 聚合形参：实参传块指针，这里逐槽装载 */
            uint32_t slots = ty_slots(&lo, pt), k;
            int32_t base = alloc_fields(&lo, slots);
            for (k = 0; k < slots; k++) {
                GtOperand ld[2];
                ld[0] = gt_op_vreg(base + (int32_t)k, 8);
                ld[1] = gt_op_mem(v, -1, 1, (int32_t)(k * 8), 8);
                emit(&lo, GT_OP_LOAD, ld, 2);
            }
            declare_var(&lo, af->params[i].name, base, pt, 1);
            continue;
        }
        declare_var(&lo, af->params[i].name, v, pt, 1);
    }
    if (af->is_closure && af->ncap) {
        /* 闭包入口：从 env 逐槽装载捕获变量（按值快照） */
        Var *env = lookup_var(&lo, "__env");
        int32_t envv = env ? env->vreg : 0;
        for (i = 0; i < af->ncap; i++) {
            int32_t cv = new_vreg(&lo);
            GtOperand ld[2];
            ld[0] = gt_op_vreg(cv, 8);
            ld[1] = gt_op_mem(envv, -1, 1, (int32_t)((i + 1) * 8), 8);
            emit(&lo, GT_OP_LOAD, ld, 2);
            declare_var(&lo, af->capnames[i], cv, af->capty[i], 1);
        }
    }
    {
        uint8_t bt = ATY_UNKNOWN;
        int32_t rv = lower_block_value(&lo, af->body, af->nbody, &bt);
        if (!lo.cur_term) {
            if (rv >= 0 && bt != ATY_VOID) {
                if (lo.has_ret_ann && lo.ret_ty != ATY_UNKNOWN && lo.ret_ty != ATY_VOID && bt != lo.ret_ty &&
                    !closure_compat(bt, lo.ret_ty) && !enum_family_compat(&lo, bt, lo.ret_ty) &&
                    !(is_dyn_ty(lo.ret_ty) && ATY_IS_STRUCT(bt))) {
                    int ok = 0;
                    int32_t cv = coerce_num(&lo, rv, bt, lo.ret_ty, &ok);
                    if (ok) {
                        rv = cv;
                        bt = lo.ret_ty;
                    } else {
                        lerr(&lo, af->line, 1, "E201", "隐式返回值类型应为 %s，实际是 %s",
                             ty_name(&lo, lo.ret_ty), ty_name(&lo, bt));
                    }
                } else if (lo.has_ret_ann && lo.ret_ty != ATY_UNKNOWN && bt != lo.ret_ty &&
                           enum_family_compat(&lo, bt, lo.ret_ty)) {
                    rv = widen_slots(&lo, rv, bt, lo.ret_ty);
                    bt = lo.ret_ty;
                }
                if (lo.has_ret_ann && is_dyn_ty(lo.ret_ty) && ATY_IS_STRUCT(bt)) {
                    rv = box_dyn(&lo, rv, bt, lo.ret_ty, af->line, 1);
                    bt = lo.ret_ty;
                }
                emit_exit_handlers(&lo);
                emit_ret_value(&lo, rv, lo.has_ret_ann ? lo.ret_ty : ATY_I64);
            } else {
                emit_exit_handlers(&lo);
                emit_ret(&lo, -1);
            }
        }
    }
    pop_scope(&lo);

    f->nparams = af->nparams;
    f->vreg_count = (uint32_t)lo.next_vreg;
    f->frame_size = 16;
    global->errors += lo.errors;
    /* 函数体内可能新建 Option[T] 等枚举项：把表所有权交回全局，避免悬垂指针 */
    global->enums = lo.enums;
    global->nenums = lo.nenums;
    while (lo.nscope > 0) pop_scope(&lo);
    free(lo.scopes);
    free(lo.defers);
    (void)idx;
    return f;
}

static void collect_enums(Lo *g, const AstProgram *prog) {
    uint32_t i, k;
    /* 第一遍：登记枚举名与变体名（枚举载荷仅支持标量） */
    for (i = 0; i < prog->nenums; i++) {
        const AstEnum *ae = prog->enums[i];
        EnumDef ed;
        memset(&ed, 0, sizeof(ed));
        ed.name = gt_xstrdup(ae->name);
        ed.nvariants = ae->nvariants;
        ed.variants = (VariantDef *)gt_xcalloc(ae->nvariants ? ae->nvariants : 1, sizeof(VariantDef));
        for (k = 0; k < ae->nvariants; k++) {
            ed.variants[k].name = gt_xstrdup(ae->variants[k].name);
            ed.variants[k].nparams = ae->variants[k].nparams;
            ed.variants[k].ptypes =
                (uint8_t *)gt_xcalloc(ae->variants[k].nparams ? ae->variants[k].nparams : 1, 1);
            if (ae->variants[k].nparams > ed.max_payload) ed.max_payload = ae->variants[k].nparams;
        }
        g->enums = (EnumDef *)gt_xrealloc(g->enums, sizeof(EnumDef) * (g->nenums + 1));
        g->enums[g->nenums++] = ed;
        for (k = 0; k + 1 < g->nenums; k++) {
            if (strcmp(g->enums[k].name, ed.name) == 0) {
                gt_diag(GT_DIAG_ERROR, "%s:%u:1: E000: 重复定义的枚举 `%s`", g->srcname, (unsigned)ae->line,
                        ae->name);
                g->errors++;
            }
        }
    }
}

/* trait 与 impl：建立 dyn 动态分发表（需在结构体登记之后调用） */
static void collect_traits(Lo *g, const AstProgram *prog) {
    uint32_t i, k;
    for (i = 0; i < prog->ntraits; i++) {
        const AstTrait *at = prog->traits[i];
        g_traits = (TraitDef *)gt_xrealloc(g_traits, sizeof(TraitDef) * (g_ntraits + 1));
        g_traits[g_ntraits].name = gt_xstrdup(at->name);
        g_traits[g_ntraits].nmethods = at->nmethods;
        g_traits[g_ntraits].methods = (char **)gt_xcalloc(at->nmethods ? at->nmethods : 1, sizeof(char *));
        for (k = 0; k < at->nmethods; k++) g_traits[g_ntraits].methods[k] = gt_xstrdup(at->methods[k]);
        g_ntraits++;
    }
    for (i = 0; i < prog->nimpls; i++) {
        const AstImpl *im = prog->impls[i];
        int si = find_struct_idx(g, im->type_name);
        int ti = im->trait_name ? find_trait_idx(im->trait_name) : -1;
        if (si < 0) continue; /* 只为结构体建立 dyn 表 */
        g_impls = (ImplDef *)gt_xrealloc(g_impls, sizeof(ImplDef) * (g_nimpls + 1));
        g_impls[g_nimpls].trait = ti;
        g_impls[g_nimpls].struct_idx = si;
        g_nimpls++;
    }
}

/* 第二遍：解析枚举载荷类型（在结构体名登记之后调用） */
static void collect_enum_payloads(Lo *g, const AstProgram *prog) {
    uint32_t i, k;
    for (i = 0; i < prog->nenums && i < g->nenums; i++) {
        const AstEnum *ae = prog->enums[i];
        for (k = 0; k < ae->nvariants; k++) {
            uint32_t j, slots = 0;
            for (j = 0; j < ae->variants[k].nparams; j++) {
                uint8_t pt = resolve_type(g, ae->variants[k].ptys[j], ae->variants[k].ptynames[j],
                                          ae->variants[k].line, 1);
                if (pt == ATY_VOID) {
                    gt_diag(GT_DIAG_ERROR, "%s:%u:1: E201: 枚举载荷不能是 void（`%s::%s`）", g->srcname,
                            (unsigned)ae->variants[k].line, ae->name, ae->variants[k].name);
                    g->errors++;
                    pt = ATY_I64;
                }
                g->enums[i].variants[k].ptypes[j] = pt;
                slots += ty_slots(g, pt);
            }
            g->enums[i].variants[k].pslots = slots;
            if (slots > g->enums[i].max_payload) g->enums[i].max_payload = slots;
        }
    }
    if (g->nstructs > (ATY_ENUM_BASE - ATY_STRUCT_BASE)) {
        gt_diag(GT_DIAG_ERROR, "%s:1:1: E000: 结构体数量超过类型编码上限", g->srcname);
        g->errors++;
    }
    if (g->nenums > (ATY_TUPLE_BASE - ATY_ENUM_BASE)) {
        gt_diag(GT_DIAG_ERROR, "%s:1:1: E000: 枚举数量超过类型编码上限", g->srcname);
        g->errors++;
    }
}

/* Option[T] 单态化：按载荷类型生成独立的枚举项，保证打印/字段访问类型正确 */
static int ensure_option_ty(Lo *g, uint8_t pt) {
    uint32_t i;
    EnumDef ed;
    char nm[128];
    char tn[96];
    if (pt == ATY_UNKNOWN) return find_enum_idx(g, "Option");
    ty_name_into(g, pt, tn, sizeof(tn));
    snprintf(nm, sizeof(nm), "Option[%s]", tn);
    for (i = 0; i < g->nenums; i++) {
        if (strcmp(g->enums[i].name, nm) == 0) return (int)i;
    }
    if (ATY_ENUM_BASE + g->nenums > ATY_TUPLE_BASE) return find_enum_idx(g, "Option");
    memset(&ed, 0, sizeof(ed));
    ed.name = gt_xstrdup(nm);
    ed.nvariants = 2;
    ed.variants = (VariantDef *)gt_xcalloc(2, sizeof(VariantDef));
    ed.variants[0].name = gt_xstrdup("Some");
    ed.variants[0].nparams = 1;
    ed.variants[0].ptypes = (uint8_t *)gt_xcalloc(1, 1);
    ed.variants[0].ptypes[0] = pt;
    ed.variants[0].pslots = ty_slots(g, pt);
    ed.variants[1].name = gt_xstrdup("None");
    ed.variants[1].nparams = 0;
    ed.variants[1].ptypes = (uint8_t *)gt_xcalloc(1, 1);
    ed.max_payload = ed.variants[0].pslots;
    g->enums = (EnumDef *)gt_xrealloc(g->enums, sizeof(EnumDef) * (g->nenums + 1));
    g->enums[g->nenums] = ed;
    return (int)g->nenums++;
}

/* 内建枚举：Option { Some(T), None } / Result { Ok(T), Err(E) }
 * 载荷类型保持 Unknown（任意值放行），值为 2 槽 [tag, payload]。 */
static void add_builtin_enum(Lo *g, const char *name, const char *v0, uint32_t p0, const char *v1,
                             uint32_t p1) {
    EnumDef ed;
    memset(&ed, 0, sizeof(ed));
    ed.name = gt_xstrdup(name);
    ed.nvariants = 2;
    ed.variants = (VariantDef *)gt_xcalloc(2, sizeof(VariantDef));
    ed.variants[0].name = gt_xstrdup(v0);
    ed.variants[0].nparams = p0;
    ed.variants[0].ptypes = (uint8_t *)gt_xcalloc(p0 ? p0 : 1, 1);
    ed.variants[1].name = gt_xstrdup(v1);
    ed.variants[1].nparams = p1;
    ed.variants[1].ptypes = (uint8_t *)gt_xcalloc(p1 ? p1 : 1, 1);
    ed.max_payload = p0 > p1 ? p0 : p1;
    g->enums = (EnumDef *)gt_xrealloc(g->enums, sizeof(EnumDef) * (g->nenums + 1));
    g->enums[g->nenums++] = ed;
}

static void install_builtin_enums(Lo *g) {
    if (find_enum_idx(g, "Option") < 0) add_builtin_enum(g, "Option", "Some", 1, "None", 0);
    if (find_enum_idx(g, "Result") < 0) add_builtin_enum(g, "Result", "Ok", 1, "Err", 1);
}

static void collect_structs(Lo *g, const AstProgram *prog) {
    uint32_t i, k;
    /* 第一遍：登记所有结构体名，保证字段/签名解析时前向引用可见 */
    for (i = 0; i < prog->nstructs; i++) {
        const AstStruct *as = prog->structs[i];
        StructDef sd;
        memset(&sd, 0, sizeof(sd));
        sd.name = gt_xstrdup(as->name);
        sd.nfields = as->nfields;
        sd.fnames = (char **)gt_xcalloc(as->nfields ? as->nfields : 1, sizeof(char *));
        sd.ftypes = (uint8_t *)gt_xcalloc(as->nfields ? as->nfields : 1, 1);
        for (k = 0; k < as->nfields; k++) sd.fnames[k] = gt_xstrdup(as->fields[k].name);
        g->structs = (StructDef *)gt_xrealloc(g->structs, sizeof(StructDef) * (g->nstructs + 1));
        g->structs[g->nstructs++] = sd;
        for (k = 0; k + 1 < g->nstructs; k++) {
            if (strcmp(g->structs[k].name, sd.name) == 0) {
                gt_diag(GT_DIAG_ERROR, "%s:%u:1: E000: 重复定义的结构体 `%s`", g->srcname, (unsigned)as->line,
                        as->name);
                g->errors++;
            }
        }
    }
}

/* 第二遍：解析字段类型（字段仅支持 i64/bool/str） */
static void collect_struct_fields(Lo *g, const AstProgram *prog) {
    uint32_t i, k;
    for (i = 0; i < prog->nstructs && i < g->nstructs; i++) {
        const AstStruct *as = prog->structs[i];
        for (k = 0; k < as->nfields; k++) {
            uint8_t ft = resolve_type(g, as->fields[k].ty, as->fields[k].tyname, as->fields[k].line, 1);
            if (ATY_IS_STRUCT(ft) || ATY_IS_ENUM(ft)) {
                gt_diag(GT_DIAG_ERROR, "%s:%u:1: E004: 字段 `%s.%s` 暂不支持聚合类型（当前仅 i64/bool/str）",
                        g->srcname, (unsigned)as->fields[k].line, as->name, as->fields[k].name);
                g->errors++;
                ft = ATY_I64;
            } else if (ft == ATY_VOID) {
                gt_diag(GT_DIAG_ERROR, "%s:%u:1: E201: 字段 `%s.%s` 不能是 void", g->srcname,
                        (unsigned)as->fields[k].line, as->name, as->fields[k].name);
                g->errors++;
                ft = ATY_I64;
            }
            g->structs[i].ftypes[k] = ft;
        }
    }
}

static void collect_sigs(Lo *g, const AstProgram *prog) {
    uint32_t i, k;
    for (i = 0; i < prog->nfuncs; i++) {
        const AstFunc *af = prog->funcs[i];
        FnSig sig;
        uint32_t dup;
        memset(&sig, 0, sizeof(sig));
        sig.name = gt_xstrdup(af->name);
        sig.ret = af->has_ret ? resolve_type(g, af->ret_ty, af->ret_tyname, af->line, 1) : ATY_I64;
        sig.nparams = af->nparams;
        sig.ptypes = (uint8_t *)gt_xcalloc(af->nparams ? af->nparams : 1, 1);
        for (k = 0; k < af->nparams; k++) {
            sig.ptypes[k] = af->params[k].has_ty
                                ? resolve_type(g, af->params[k].ty, af->params[k].tyname, af->params[k].line, 1)
                                : ATY_UNKNOWN;
            /* 聚合参数按“块指针”传递，调用方负责打包 */
        }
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
        uint8_t decl_ty;
        if (!eval_const(g, ac->init, &v, &ty)) {
            gt_diag(GT_DIAG_ERROR, "%s:%u:1: E206: 常量 `%s` 的初始值不是常量表达式", g->srcname, (unsigned)ac->line,
                    ac->name);
            g->errors++;
            continue;
        }
        decl_ty = ac->has_ty ? resolve_type(g, ac->ty, ac->tyname, ac->line, 1) : ty;
        if (ATY_IS_STRUCT(decl_ty)) {
            gt_diag(GT_DIAG_ERROR, "%s:%u:1: E004: 常量不支持结构体类型（`%s`）", g->srcname, (unsigned)ac->line,
                    ac->name);
            g->errors++;
            continue;
        }
        if (ac->has_ty && decl_ty != ty && decl_ty != ATY_UNKNOWN) {
            gt_diag(GT_DIAG_ERROR, "%s:%u:1: E202: 常量 `%s` 声明为 %s，实际是 %s", g->srcname, (unsigned)ac->line,
                    ac->name, ty_name(g, decl_ty), ty_name(g, ty));
            g->errors++;
            continue;
        }
        g->consts = (ConstDef *)gt_xrealloc(g->consts, sizeof(ConstDef) * (g->nconst + 1));
        g->consts[g->nconst].name = gt_xstrdup(ac->name);
        g->consts[g->nconst].value = v;
        g->consts[g->nconst].ty = ac->has_ty ? decl_ty : ty;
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
    for (i = 0; i < g->nstructs; i++) {
        uint32_t k;
        free(g->structs[i].name);
        for (k = 0; k < g->structs[i].nfields; k++) free(g->structs[i].fnames[k]);
        free(g->structs[i].fnames);
        free(g->structs[i].ftypes);
    }
    free(g->structs);
    for (i = 0; i < g->nenums; i++) {
        uint32_t k;
        free(g->enums[i].name);
        for (k = 0; k < g->enums[i].nvariants; k++) {
            free(g->enums[i].variants[k].name);
            free(g->enums[i].variants[k].ptypes);
        }
        free(g->enums[i].variants);
    }
    free(g->enums);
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
    g_used_floats = 0;
    reset_strs();
    reset_tuples();
    reset_closures();
    reset_traits();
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
    collect_structs(&g, prog);
    collect_traits(&g, prog);
    collect_enums(&g, prog);
    install_builtin_enums(&g);
    collect_struct_fields(&g, prog);
    collect_enum_payloads(&g, prog);
    collect_sigs(&g, prog);
    collect_consts(&g, prog);
    if (g.errors == 0) {
        for (i = 0; i < nfuncs; i++) {
            GtFunc *f = lower_func(&g, prog->funcs[i], i);
            funcs = (GtFunc **)gt_xrealloc(funcs, sizeof(GtFunc *) * (i + 1));
            funcs[i] = f;
        }
        /* 闭包函数：创建点入队，主函数降级后统一生成（可能继续入队） */
        {
            uint32_t k = 0;
            while (k < g_nclos && g.errors == 0) {
                AstFunc *cf = g_closures[k++];
                GtFunc *f = lower_func(&g, cf, nfuncs);
                funcs = (GtFunc **)gt_xrealloc(funcs, sizeof(GtFunc *) * (nfuncs + 1));
                funcs[nfuncs++] = f;
            }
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

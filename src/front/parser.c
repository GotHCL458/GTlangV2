#include "gt_ast.h"

#include "gt_diag.h"

#include <stdarg.h>

/* GTLang 递归下降解析器（子集）。语法参照 docs/GTLang_语法与特性大全.md 附录 A。
 * 不支持的构造会给出 E002/E004 诊断并终止本次解析，而不是静默误解析。 */

typedef struct Ps {
    const char *name;
    const GtTokens *t;
    uint32_t i;
    int errors;
    bool failed;
    /* 预扫描得到的结构体名，用于区分 `Name { ... }` 与普通块 */
    char **struct_names;
    uint32_t n_struct_names;
    int no_cond_if; /* 列表推导的迭代表达式内不解析三元 if */
    struct AstProgram *prog; /* 顶层程序（用于嵌套函数提升） */
    char **generics; /* 当前作用中的泛型参数名（解析期按 Unknown 处理） */
    uint32_t ngenerics, capgen;
} Ps;

static void push_generic(Ps *p, const char *name) {
    uint32_t i;
    if (!name) return;
    for (i = 0; i < p->ngenerics; i++) {
        if (strcmp(p->generics[i], name) == 0) return;
    }
    if (p->ngenerics == p->capgen) {
        p->capgen = p->capgen ? p->capgen * 2 : 8;
        p->generics = (char **)gt_xrealloc(p->generics, sizeof(char *) * p->capgen);
    }
    p->generics[p->ngenerics++] = gt_xstrdup(name);
}

static void pop_generics(Ps *p, uint32_t base) {
    while (p->ngenerics > base) free(p->generics[--p->ngenerics]);
}

static bool is_generic_name(Ps *p, const char *name) {
    uint32_t i;
    for (i = 0; i < p->ngenerics; i++) {
        if (strcmp(p->generics[i], name) == 0) return true;
    }
    return false;
}

static char *dup_text(const char *s);

static bool is_struct_name(Ps *p, const char *name) {
    uint32_t i;
    for (i = 0; i < p->n_struct_names; i++) {
        if (strcmp(p->struct_names[i], name) == 0) return true;
    }
    return false;
}

static void remember_struct_name(Ps *p, const char *name) {
    uint32_t i;
    for (i = 0; i < p->n_struct_names; i++) {
        if (strcmp(p->struct_names[i], name) == 0) return;
    }
    p->struct_names = (char **)gt_xrealloc(p->struct_names, sizeof(char *) * (p->n_struct_names + 1));
    p->struct_names[p->n_struct_names++] = dup_text(name);
}

static void free_struct_names(Ps *p) {
    uint32_t i;
    for (i = 0; i < p->n_struct_names; i++) free(p->struct_names[i]);
    free(p->struct_names);
    p->struct_names = NULL;
    p->n_struct_names = 0;
}

static GtToken *cur(Ps *p) { return &p->t->items[p->i]; }
static GtToken *peek(Ps *p, uint32_t k) {
    uint32_t j = p->i + k;
    if (j >= p->t->count) j = p->t->count - 1;
    return &p->t->items[j];
}
static bool at(Ps *p, GtTok k) { return cur(p)->kind == (uint8_t)k; }
static GtToken *advance(Ps *p) {
    GtToken *t = cur(p);
    if (p->i + 1 < p->t->count) p->i++;
    return t;
}
static bool accept(Ps *p, GtTok k) {
    if (at(p, k)) {
        advance(p);
        return true;
    }
    return false;
}

static void perr(Ps *p, const GtToken *t, const char *fmt, ...) {
    char msg[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);
    gt_diag(GT_DIAG_ERROR, "%s:%u:%u: E002: %s", p->name, (unsigned)t->line, (unsigned)t->col, msg);
    p->errors++;
    p->failed = true;
}

static void perr_unsupported(Ps *p, const char *what) {
    perr(p, cur(p), "暂不支持 %s（当前语法子集：i64/bool 函数、变量、if/while/loop/for、调用与整型运算）", what);
}

static bool expect(Ps *p, GtTok k, const char *what) {
    if (accept(p, k)) return true;
    perr(p, cur(p), "期望 %s，实际是 %s", what, gt_tok_name((GtTok)cur(p)->kind));
    return false;
}

static char *dup_text(const char *s) { return gt_xstrdup(s ? s : ""); }

/* ---------------- 节点构造 ---------------- */

static AstExpr *new_expr(uint8_t kind, uint16_t line, uint16_t col) {
    AstExpr *e = (AstExpr *)gt_xcalloc(1, sizeof(AstExpr));
    e->kind = kind;
    e->line = line;
    e->col = col;
    return e;
}

static AstStmt *new_stmt(uint8_t kind, uint16_t line, uint16_t col) {
    AstStmt *s = (AstStmt *)gt_xcalloc(1, sizeof(AstStmt));
    s->kind = kind;
    s->line = line;
    s->col = col;
    return s;
}

static void free_expr(AstExpr *e);
static void free_pat(AstPattern *p);
static void free_body(AstStmt **body, uint32_t n);
static AstStmt *parse_if_stmt(Ps *p);
static AstFunc *parse_fn(Ps *p);
static AstExpr *parse_closure(Ps *p, const char *single_name);

static void push_stmt(AstStmt ***arr, uint32_t *n, AstStmt *s) {
    *arr = (AstStmt **)gt_xrealloc(*arr, sizeof(AstStmt *) * (*n + 1));
    (*arr)[(*n)++] = s;
}

static void push_func(AstProgram *prog, AstFunc *f) {
    prog->funcs = (AstFunc **)gt_xrealloc(prog->funcs, sizeof(AstFunc *) * (prog->nfuncs + 1));
    prog->funcs[prog->nfuncs++] = f;
}

static void push_const(AstProgram *prog, AstConst *c) {
    prog->consts = (AstConst **)gt_xrealloc(prog->consts, sizeof(AstConst *) * (prog->nconsts + 1));
    prog->consts[prog->nconsts++] = c;
}

static void push_struct(AstProgram *prog, AstStruct *s) {
    prog->structs = (AstStruct **)gt_xrealloc(prog->structs, sizeof(AstStruct *) * (prog->nstructs + 1));
    prog->structs[prog->nstructs++] = s;
}

static void push_enum(AstProgram *prog, AstEnum *e) {
    prog->enums = (AstEnum **)gt_xrealloc(prog->enums, sizeof(AstEnum *) * (prog->nenums + 1));
    prog->enums[prog->nenums++] = e;
}

/* ---------------- 表达式 ---------------- */

static AstExpr *parse_expr(Ps *p, int min_prec);
static AstExpr *parse_unary(Ps *p);

/* 解析类型：内建类型返回 AstType；未知标识符按结构体名保留到 tyname，降级期再解析 */
static AstType parse_type(Ps *p, char **out_name);

static const char *ast_ty_text(AstType t) {
    switch (t) {
    case ATY_I64: return "i64";
    case ATY_BOOL: return "bool";
    case ATY_STR: return "str";
    case ATY_F64: return "f64";
    case ATY_F32: return "f32";
    case ATY_VOID: return "void";
    default: return "?";
    }
}

/* 容器/数组类型：list[T] / set[T] / map[K,V] / [T; N]。统一归一化为名字串，
 * 由降级期合成参数化类型表项（[T; N] 按 list 表示，长度取字面量元素个数）。 */
static AstType parse_container_type(Ps *p, const char *tag, char **out_name) {
    char buf[320];
    size_t len = 0;
    len += (size_t)snprintf(buf, sizeof(buf), "%s[", tag);
    if (!expect(p, GT_TK_LBRACKET, "[")) return ATY_OTHER;
    for (;;) {
        char *sub = NULL;
        AstType st = parse_type(p, &sub);
        const char *nm;
        if (p->failed) {
            free(sub);
            return ATY_OTHER;
        }
        nm = sub ? sub : ast_ty_text(st);
        if (len + strlen(nm) + 3 >= sizeof(buf)) {
            free(sub);
            perr(p, cur(p), "容器类型过长");
            return ATY_OTHER;
        }
        if (len && buf[len - 1] != '[') buf[len++] = ',';
        memcpy(buf + len, nm, strlen(nm));
        len += strlen(nm);
        free(sub);
        if (accept(p, GT_TK_COMMA)) continue;
        break;
    }
    if (accept(p, GT_TK_SEMI)) {
        /* [T; N] 的长度：解析后丢弃（统一按 list 表示） */
        if (!accept(p, GT_TK_INT)) {
            perr(p, cur(p), "数组长度必须是整数字面量");
            return ATY_OTHER;
        }
    }
    if (!expect(p, GT_TK_RBRACKET, "]")) return ATY_OTHER;
    buf[len++] = ']';
    buf[len] = '\0';
    if (out_name) *out_name = dup_text(buf);
    return ATY_OTHER;
}

/* 解析类型：内建类型返回 AstType；未知标识符按结构体名保留到 tyname，降级期再解析。
 * 元组类型 (T1, T2, ...) 归一化为名字串 "(T1,T2,...)"，由降级期合成元组表项。 */
static AstType parse_type(Ps *p, char **out_name) {
    GtToken *t = cur(p);
    if (out_name) *out_name = NULL;
    if (accept(p, GT_TK_BANG)) return ATY_VOID;
    if (accept(p, GT_TK_FN)) {
        if (out_name) *out_name = dup_text("fn");
        return ATY_OTHER;
    }
    if (at(p, GT_TK_PIPE)) {
        /* 闭包类型注解 |T1, T2| -> R：参数/返回类型仅作占位 */
        advance(p);
        while (!at(p, GT_TK_PIPE) && !at(p, GT_TK_EOF)) advance(p);
        accept(p, GT_TK_PIPE);
        if (accept(p, GT_TK_ARROW)) {
            char *sub = NULL;
            parse_type(p, &sub);
            free(sub);
        }
        if (out_name) *out_name = dup_text("fn");
        return ATY_OTHER;
    }
    if (at(p, GT_TK_AMP)) {
        /* &T / &mut T：借用按值透传（借用检查尚未落地） */
        advance(p);
        if (at(p, GT_TK_MUT)) advance(p);
        return parse_type(p, out_name);
    }
    if (at(p, GT_TK_LBRACKET)) {
        AstType at = parse_container_type(p, "arr", out_name);
        return at;
    }
    if (at(p, GT_TK_LPAREN)) {
        char buf[512];
        size_t len = 0;
        advance(p);
        buf[len++] = '(';
        for (;;) {
            char *sub = NULL;
            AstType st = parse_type(p, &sub);
            const char *nm;
            if (p->failed) {
                free(sub);
                return ATY_OTHER;
            }
            nm = sub ? sub : ast_ty_text(st);
            if (len + strlen(nm) + 3 >= sizeof(buf)) {
                free(sub);
                perr(p, cur(p), "元组类型过长");
                return ATY_OTHER;
            }
            if (len > 1) buf[len++] = ',';
            memcpy(buf + len, nm, strlen(nm));
            len += strlen(nm);
            free(sub);
            if (accept(p, GT_TK_COMMA)) continue;
            break;
        }
        if (!expect(p, GT_TK_RPAREN, ")")) return ATY_OTHER;
        buf[len++] = ')';
        buf[len] = '\0';
        if (out_name) *out_name = dup_text(buf);
        return ATY_OTHER;
    }
    if (at(p, GT_TK_QUESTION)) {
        /* ?T → Option[T] */
        advance(p);
        {
            char *sub = NULL;
            AstType st = parse_type(p, &sub);
            char buf[160];
            const char *nm = sub ? sub : ast_ty_text(st);
            snprintf(buf, sizeof(buf), "Option[%s]", nm);
            free(sub);
            if (out_name) *out_name = dup_text(buf);
        }
        return ATY_OTHER;
    }
    if (at(p, GT_TK_LBRACKET) || at(p, GT_TK_PIPE)) {
        perr_unsupported(p, "复合类型");
        return ATY_OTHER;
    }
    if (t->kind != GT_TK_IDENT) {
        perr(p, t, "期望类型名，实际是 %s", gt_tok_name((GtTok)t->kind));
        return ATY_OTHER;
    }
    if (is_generic_name(p, t->text)) {
        /* 泛型参数：解析期按 Unknown 放行（值层面按具体类型传递） */
        advance(p);
        if (out_name) *out_name = NULL;
        return ATY_UNKNOWN;
    }
    if ((strcmp(t->text, "Option") == 0 || strcmp(t->text, "option") == 0 ||
         strcmp(t->text, "Result") == 0 || strcmp(t->text, "result") == 0) &&
        peek(p, 1)->kind == GT_TK_LBRACKET) {
        const char *canon = (t->text[0] == 'O' || t->text[0] == 'o') ? "Option" : "Result";
        advance(p);
        advance(p);
        {
            int depth = 1;
            while (depth > 0 && !at(p, GT_TK_EOF)) {
                if (at(p, GT_TK_LBRACKET)) depth++;
                else if (at(p, GT_TK_RBRACKET)) depth--;
                advance(p);
            }
        }
        if (out_name) *out_name = dup_text(canon);
        return ATY_OTHER;
    }
    if ((strcmp(t->text, "list") == 0 || strcmp(t->text, "List") == 0) && peek(p, 1)->kind == GT_TK_LBRACKET) {
        advance(p);
        return parse_container_type(p, "list", out_name);
    }
    if ((strcmp(t->text, "set") == 0 || strcmp(t->text, "Set") == 0) && peek(p, 1)->kind == GT_TK_LBRACKET) {
        advance(p);
        return parse_container_type(p, "set", out_name);
    }
    if ((strcmp(t->text, "map") == 0 || strcmp(t->text, "Map") == 0 || strcmp(t->text, "dict") == 0) &&
        peek(p, 1)->kind == GT_TK_LBRACKET) {
        advance(p);
        return parse_container_type(p, "map", out_name);
    }
    if (strcmp(t->text, "list") == 0 || strcmp(t->text, "List") == 0) {
        advance(p);
        if (out_name) *out_name = dup_text("list[?]");
        return ATY_OTHER;
    }
    if (strcmp(t->text, "set") == 0 || strcmp(t->text, "Set") == 0) {
        advance(p);
        if (out_name) *out_name = dup_text("set[?]");
        return ATY_OTHER;
    }
    if (strcmp(t->text, "map") == 0 || strcmp(t->text, "Map") == 0 || strcmp(t->text, "dict") == 0) {
        advance(p);
        if (out_name) *out_name = dup_text("map[?,?]");
        return ATY_OTHER;
    }
    if (strcmp(t->text, "dyn") == 0 && peek(p, 1)->kind == GT_TK_IDENT) {
        /* dyn Trait 胖指针类型 */
        char buf[160];
        advance(p);
        snprintf(buf, sizeof(buf), "dyn %s", cur(p)->text);
        advance(p);
        if (out_name) *out_name = dup_text(buf);
        return ATY_OTHER;
    }
    advance(p);
    if (strcmp(t->text, "i64") == 0 || strcmp(t->text, "int") == 0 || strcmp(t->text, "i8") == 0 ||
        strcmp(t->text, "i16") == 0 || strcmp(t->text, "i32") == 0 || strcmp(t->text, "u8") == 0 ||
        strcmp(t->text, "u16") == 0 || strcmp(t->text, "u32") == 0 || strcmp(t->text, "u64") == 0 ||
        strcmp(t->text, "isize") == 0 || strcmp(t->text, "usize") == 0 || strcmp(t->text, "char") == 0) {
        return ATY_I64;
    }
    if (strcmp(t->text, "bool") == 0) return ATY_BOOL;
    if (strcmp(t->text, "str") == 0 || strcmp(t->text, "string") == 0) return ATY_STR;
    if (strcmp(t->text, "void") == 0) return ATY_VOID;
    if (strcmp(t->text, "f64") == 0 || strcmp(t->text, "float") == 0 || strcmp(t->text, "double") == 0) {
        return ATY_F64;
    }
    if (strcmp(t->text, "f32") == 0 || strcmp(t->text, "float32") == 0) return ATY_F32;
    if (strcmp(t->text, "decimal") == 0 || strcmp(t->text, "dec") == 0) return ATY_DEC;
    if (out_name) *out_name = dup_text(t->text);
    return ATY_OTHER;
}

static int bin_prec(GtTok k) {
    switch (k) {
    case GT_TK_QUESTIONQUESTION: return 1;
    case GT_TK_OROR: return 2;
    case GT_TK_ANDAND: return 3;
    case GT_TK_PIPE: return 4;
    case GT_TK_CARET: return 5;
    case GT_TK_AMP: return 6;
    case GT_TK_EQ:
    case GT_TK_NE: return 7;
    case GT_TK_IN: return 7;
    case GT_TK_LT:
    case GT_TK_LE:
    case GT_TK_GT:
    case GT_TK_GE: return 8;
    case GT_TK_SHL:
    case GT_TK_SHR: return 9;
    case GT_TK_PLUS:
    case GT_TK_MINUS: return 10;
    case GT_TK_STAR:
    case GT_TK_SLASH:
    case GT_TK_SLASHSLASH:
    case GT_TK_PERCENT: return 11;
    default: return 0;
    }
}

static uint8_t bin_op(GtTok k) {
    switch (k) {
    case GT_TK_PLUS: return AB_ADD;
    case GT_TK_MINUS: return AB_SUB;
    case GT_TK_STAR: return AB_MUL;
    case GT_TK_SLASH: return AB_DIV;
    case GT_TK_SLASHSLASH: return AB_IDIV;
    case GT_TK_PERCENT: return AB_MOD;
    case GT_TK_SHL: return AB_SHL;
    case GT_TK_SHR: return AB_SHR;
    case GT_TK_AMP: return AB_BAND;
    case GT_TK_PIPE: return AB_BOR;
    case GT_TK_CARET: return AB_BXOR;
    case GT_TK_EQ: return AB_EQ;
    case GT_TK_NE: return AB_NE;
    case GT_TK_LT: return AB_LT;
    case GT_TK_LE: return AB_LE;
    case GT_TK_GT: return AB_GT;
    case GT_TK_GE: return AB_GE;
    case GT_TK_ANDAND: return AB_LAND;
    case GT_TK_OROR: return AB_LOR;
    case GT_TK_QUESTIONQUESTION: return AB_COALESCE;
    case GT_TK_IN: return AB_IN;
    default: return AB_ADD;
    }
}

/* 行首出现这些符号时终止上一行表达式（文档 3.4） */
static bool is_line_breaker(GtTok k) {
    return k == GT_TK_PLUS || k == GT_TK_MINUS || k == GT_TK_STAR || k == GT_TK_AMP ||
           k == GT_TK_BANG || k == GT_TK_TILDE || k == GT_TK_SLASHSLASH;
}

static AstStmt *parse_block(Ps *p);
static AstPattern *parse_pattern(Ps *p);
static AstExpr *parse_match_expr(Ps *p);

static AstExpr *parse_if_expr(Ps *p) {
    GtToken *kw = advance(p); /* if */
    AstExpr *e = new_expr(AX_IF, kw->line, kw->col);
    uint32_t cap = 0;
    if (at(p, GT_TK_LET)) {
        perr_unsupported(p, "if let 模式匹配");
        return NULL;
    }
    for (;;) {
        AstBranch br;
        memset(&br, 0, sizeof(br));
        br.cond = parse_expr(p, 0);
        if (!br.cond) return NULL;
        br.body = NULL;
        br.nbody = 0;
        {
            AstStmt *blk = parse_block(p);
            if (!blk) return NULL;
            br.body = blk->u.block.body;
            br.nbody = blk->u.block.nbody;
            free(blk);
        }
        if (e->u.ifx.nbranch == cap) {
            cap = cap ? cap * 2 : 2;
            e->u.ifx.branches = (AstBranch *)gt_xrealloc(e->u.ifx.branches, sizeof(AstBranch) * cap);
        }
        e->u.ifx.branches[e->u.ifx.nbranch++] = br;
        if (!accept(p, GT_TK_ELIF)) break;
    }
    if (accept(p, GT_TK_ELSE)) {
        e->u.ifx.has_else = 1;
        if (at(p, GT_TK_IF)) {
            AstExpr *inner = parse_if_expr(p);
            AstStmt *s;
            if (!inner) return NULL;
            s = new_stmt(AS_EXPR, inner->line, inner->col);
            s->u.expr = inner;
            push_stmt(&e->u.ifx.else_body, &e->u.ifx.nelse, s);
        } else {
            AstStmt *blk = parse_block(p);
            if (!blk) return NULL;
            e->u.ifx.else_body = blk->u.block.body;
            e->u.ifx.nelse = blk->u.block.nbody;
            free(blk);
        }
    }
    return e;
}

static AstExpr *parse_call(Ps *p, AstExpr *callee, GtToken *lp) {
    AstExpr *e = new_expr(AX_CALL, lp->line, lp->col);
    e->u.call.callee = callee;
    while (!at(p, GT_TK_RPAREN)) {
        AstExpr *a = parse_expr(p, 0);
        if (!a) return NULL;
        e->u.call.args = (AstExpr **)gt_xrealloc(e->u.call.args, sizeof(AstExpr *) * (e->u.call.nargs + 1));
        e->u.call.args[e->u.call.nargs++] = a;
        if (!accept(p, GT_TK_COMMA)) break;
    }
    if (!expect(p, GT_TK_RPAREN, ")")) return NULL;
    return e;
}

/* ---------------- 字符串插值 ---------------- */

static bool id_start(unsigned char c) {
    return c == '_' || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c >= 0x80;
}
static bool id_cont(unsigned char c) { return id_start(c) || (c >= '0' && c <= '9'); }

static AstExpr *mk_str_owned(char *s, uint16_t line, uint16_t col) {
    AstExpr *e = new_expr(AX_STR, line, col);
    size_t i;
    for (i = 0; s[i]; i++) {
        if ((unsigned char)s[i] == 0x01) s[i] = '$';
    }
    e->u.str = s;
    return e;
}

static AstExpr *parse_fragment(Ps *outer, const char *src, uint16_t line, uint16_t col) {
    GtTokens toks;
    Ps sub;
    AstExpr *e;
    int errs = 0;
    memset(&toks, 0, sizeof(toks));
    if (!gt_lex_all(outer->name, src, &toks, &errs)) {
        gt_tokens_free(&toks);
        return NULL;
    }
    memset(&sub, 0, sizeof(sub));
    sub.name = outer->name;
    sub.t = &toks;
    e = parse_expr(&sub, 0);
    if (!e || sub.failed || !at(&sub, GT_TK_EOF)) {
        gt_diag(GT_DIAG_ERROR, "%s:%u:%u: E002: 字符串插值表达式解析失败", outer->name, (unsigned)line,
                (unsigned)col);
        free_expr(e);
        gt_tokens_free(&toks);
        return NULL;
    }
    gt_tokens_free(&toks);
    return e;
}

static AstExpr *mk_str_call(AstExpr *arg, uint16_t line, uint16_t col) {
    AstExpr *callee = new_expr(AX_IDENT, line, col);
    AstExpr *call;
    callee->u.ident.name = dup_text("str");
    call = new_expr(AX_CALL, line, col);
    call->u.call.callee = callee;
    call->u.call.args = (AstExpr **)gt_xmalloc(sizeof(AstExpr *));
    call->u.call.args[0] = arg;
    call->u.call.nargs = 1;
    return call;
}

static AstExpr *concat_part(AstExpr *acc, AstExpr *part, uint16_t line, uint16_t col) {
    AstExpr *bin;
    if (!acc) return part;
    bin = new_expr(AX_BINARY, line, col);
    bin->u.bin.op = AB_ADD;
    bin->u.bin.l = acc;
    bin->u.bin.r = part;
    return bin;
}

/* 返回 NULL 表示没有插值（调用方按普通字符串处理） */
static AstExpr *build_interp(Ps *p, const char *text, uint16_t line, uint16_t col) {
    size_t n = strlen(text), i = 0, ln = 0;
    char *lit = (char *)gt_xmalloc(n + 1);
    AstExpr *acc = NULL;
    int has = 0;
    while (i < n) {
        unsigned char c = (unsigned char)text[i];
        if (c == 0x01) {
            lit[ln++] = '$';
            i++;
            continue;
        }
        if (c != '$') {
            lit[ln++] = (char)c;
            i++;
            continue;
        }
        /* $name 或 ${expr} */
        {
            AstExpr *ex = NULL;
            if (i + 1 < n && text[i + 1] == '{') {
                size_t j = i + 2;
                int depth = 1;
                while (j < n) {
                    char d = text[j];
                    if (d == '"') {
                        j++;
                        while (j < n && text[j] != '"') {
                            if (text[j] == '\\' && j + 1 < n) j++;
                            j++;
                        }
                        if (j < n) j++;
                        continue;
                    }
                    if (d == '{') depth++;
                    else if (d == '}') {
                        depth--;
                        if (depth == 0) break;
                    }
                    j++;
                }
                if (j >= n || depth != 0) {
                    perr(p, cur(p), "字符串插值 ${...} 未闭合");
                    free(lit);
                    return NULL;
                }
                if (j > i + 2) {
                    char *frag = (char *)gt_xmalloc(j - i - 1);
                    memcpy(frag, text + i + 2, j - i - 2);
                    frag[j - i - 2] = '\0';
                    ex = parse_fragment(p, frag, line, col);
                    free(frag);
                    if (!ex) {
                        free(lit);
                        return NULL;
                    }
                }
                i = j + 1;
            } else if (i + 1 < n && id_start((unsigned char)text[i + 1])) {
                size_t j = i + 1;
                while (j < n && id_cont((unsigned char)text[j])) j++;
                ex = new_expr(AX_IDENT, line, col);
                ex->u.ident.name = (char *)gt_xmalloc(j - i);
                memcpy(ex->u.ident.name, text + i + 1, j - i - 1);
                ex->u.ident.name[j - i - 1] = '\0';
                i = j;
            } else {
                lit[ln++] = '$';
                i++;
                continue;
            }
            if (ln) {
                char *seg = (char *)gt_xmalloc(ln + 1);
                memcpy(seg, lit, ln);
                seg[ln] = '\0';
                acc = concat_part(acc, mk_str_owned(seg, line, col), line, col);
                ln = 0;
            }
            acc = concat_part(acc, mk_str_call(ex, line, col), line, col);
            has = 1;
        }
    }
    if (ln) {
        char *seg = (char *)gt_xmalloc(ln + 1);
        memcpy(seg, lit, ln);
        seg[ln] = '\0';
        acc = concat_part(acc, mk_str_owned(seg, line, col), line, col);
    }
    free(lit);
    return has ? acc : NULL;
}

static AstExpr *parse_primary(Ps *p) {
    GtToken *t = cur(p);
    switch ((GtTok)t->kind) {
    case GT_TK_INT: {
        AstExpr *e = new_expr(AX_INT, t->line, t->col);
        e->u.ival = t->ival;
        advance(p);
        return e;
    }
    case GT_TK_TRUE:
    case GT_TK_FALSE: {
        AstExpr *e = new_expr(AX_BOOL, t->line, t->col);
        e->u.ival = (t->kind == GT_TK_TRUE);
        advance(p);
        return e;
    }
    case GT_TK_IDENT: {
        AstExpr *e;
        if (strcmp(t->text, "comptime") == 0 && peek(p, 1)->kind == GT_TK_LBRACE) {
            AstStmt *blk;
            e = new_expr(AX_BLOCK, t->line, t->col);
            advance(p);
            blk = parse_block(p);
            if (!blk) return NULL;
            e->u.blk.body = blk->u.block.body;
            e->u.blk.n = blk->u.block.nbody;
            free(blk);
            return e;
        }
        e = new_expr(AX_IDENT, t->line, t->col);
        e->u.ident.name = dup_text(t->text);
        advance(p);
        if (strcmp(e->u.ident.name, "dyn") == 0 && at(p, GT_TK_IDENT) && peek(p, 1)->kind == GT_TK_LPAREN) {
            /* dyn Trait(expr) 显式装箱 */
            AstExpr *box = new_expr(AX_DYNBOX, t->line, t->col);
            AstExpr *arg;
            box->u.dynbox.traitname = dup_text(cur(p)->text);
            advance(p); /* Trait */
            advance(p); /* ( */
            arg = parse_expr(p, 0);
            if (!arg) return NULL;
            if (!expect(p, GT_TK_RPAREN, ")")) return NULL;
            box->u.dynbox.e = arg;
            free_expr(e);
            return box;
        }
        return e;
    }
    case GT_TK_FLOAT: {
        AstExpr *e = new_expr(AX_FLOAT, t->line, t->col);
        e->u.fval = t->fval;
        advance(p);
        return e;
    }
    case GT_TK_DECIMAL: {
        AstExpr *e = new_expr(AX_DECIMAL, t->line, t->col);
        e->u.dec = dup_text(t->text);
        advance(p);
        return e;
    }
    case GT_TK_ASMRAW: {
        AstExpr *e = new_expr(AX_ASM, t->line, t->col);
        e->u.dec = dup_text(t->text);
        advance(p);
        return e;
    }
    case GT_TK_STRING: {
        char *txt = dup_text(t->text);
        AstExpr *e = build_interp(p, txt, t->line, t->col);
        if (!e) {
            if (p->failed) {
                free(txt);
                return NULL;
            }
            e = mk_str_owned(txt, t->line, t->col);
        } else {
            free(txt);
        }
        advance(p);
        return e;
    }
    case GT_TK_RAWSTRING: {
        AstExpr *e = new_expr(AX_STR, t->line, t->col);
        e->u.str = dup_text(t->text);
        advance(p);
        return e;
    }
    case GT_TK_LPAREN: {
        AstExpr *e;
        GtToken *lp = t;
        advance(p);
        if (at(p, GT_TK_RPAREN)) {
            perr_unsupported(p, "空元组 ()");
            return NULL;
        }
        e = parse_expr(p, 0);
        if (!e) return NULL;
        if (at(p, GT_TK_COMMA)) {
            AstExpr *tup = new_expr(AX_TUPLE, lp->line, lp->col);
            tup->u.tup.elems = (AstExpr **)gt_xrealloc(tup->u.tup.elems, sizeof(AstExpr *));
            tup->u.tup.elems[tup->u.tup.n++] = e;
            while (accept(p, GT_TK_COMMA)) {
                AstExpr *nx;
                if (at(p, GT_TK_RPAREN)) break;
                nx = parse_expr(p, 0);
                if (!nx) {
                    free_expr(tup);
                    return NULL;
                }
                tup->u.tup.elems =
                    (AstExpr **)gt_xrealloc(tup->u.tup.elems, sizeof(AstExpr *) * (tup->u.tup.n + 1));
                tup->u.tup.elems[tup->u.tup.n++] = nx;
            }
            if (!expect(p, GT_TK_RPAREN, ")")) {
                free_expr(tup);
                return NULL;
            }
            if (tup->u.tup.n < 2) {
                perr(p, lp, "元组至少需要两个元素");
                free_expr(tup);
                return NULL;
            }
            return tup;
        }
        if (!expect(p, GT_TK_RPAREN, ")")) return NULL;
        return e;
    }
    case GT_TK_IF:
        return parse_if_expr(p);
    case GT_TK_MATCH:
        return parse_match_expr(p);
    case GT_TK_DO: {
        AstExpr *e = new_expr(AX_BLOCK, t->line, t->col);
        AstStmt *blk;
        advance(p);
        blk = parse_block(p);
        if (!blk) return NULL;
        e->u.blk.body = blk->u.block.body;
        e->u.blk.n = blk->u.block.nbody;
        free(blk);
        return e;
    }
    case GT_TK_TRY:
        perr_unsupported(p, "try 表达式");
        return NULL;
    case GT_TK_LBRACKET: {
        AstExpr *e = new_expr(AX_LISTLIT, t->line, t->col);
        GtToken *lb = t;
        advance(p);
        if (accept(p, GT_TK_RBRACKET)) return e;
        {
            AstExpr *first = parse_expr(p, 0);
            if (!first) return NULL;
            if (at(p, GT_TK_FOR)) {
                AstExpr *c = new_expr(AX_COMPREH, lb->line, lb->col);
                c->u.comp.expr = first;
                advance(p);
                if (!at(p, GT_TK_IDENT)) {
                    perr(p, cur(p), "列表推导期望循环变量名");
                    return NULL;
                }
                c->u.comp.var = dup_text(cur(p)->text);
                advance(p);
                if (!expect(p, GT_TK_IN, "in")) return NULL;
                p->no_cond_if++;
                c->u.comp.iter = parse_expr(p, 0);
                if (!c->u.comp.iter) {
                    p->no_cond_if--;
                    return NULL;
                }
                if (accept(p, GT_TK_DOTDOT)) {
                    AstExpr *r = new_expr(AX_RANGE, lb->line, lb->col);
                    r->u.rng.lo = c->u.comp.iter;
                    r->u.rng.hi = parse_expr(p, 0);
                    if (!r->u.rng.hi) {
                        p->no_cond_if--;
                        return NULL;
                    }
                    c->u.comp.iter = r;
                }
                p->no_cond_if--;
                if (accept(p, GT_TK_IF)) {
                    c->u.comp.cond = parse_expr(p, 0);
                    if (!c->u.comp.cond) return NULL;
                }
                if (!expect(p, GT_TK_RBRACKET, "]")) return NULL;
                return c;
            }
            e->u.list.elems = (AstExpr **)gt_xrealloc(e->u.list.elems, sizeof(AstExpr *));
            e->u.list.elems[e->u.list.n++] = first;
            while (accept(p, GT_TK_COMMA)) {
                AstExpr *nx;
                if (at(p, GT_TK_RBRACKET)) break;
                nx = parse_expr(p, 0);
                if (!nx) {
                    free_expr(e);
                    return NULL;
                }
                e->u.list.elems = (AstExpr **)gt_xrealloc(e->u.list.elems, sizeof(AstExpr *) * (e->u.list.n + 1));
                e->u.list.elems[e->u.list.n++] = nx;
            }
            if (!expect(p, GT_TK_RBRACKET, "]")) {
                free_expr(e);
                return NULL;
            }
            return e;
        }
    }
    case GT_TK_PIPE:
    case GT_TK_OROR:
        return parse_closure(p, NULL);
    default:
        perr(p, t, "期望表达式，实际是 %s", gt_tok_name((GtTok)t->kind));
        return NULL;
    }
}

static AstExpr *parse_struct_lit(Ps *p, AstExpr *ident) {
    AstExpr *e = new_expr(AX_STRUCTLIT, ident->line, ident->col);
    e->u.slit.name = dup_text(ident->u.ident.name);
    free_expr(ident);
    if (!expect(p, GT_TK_LBRACE, "{")) return NULL;
    while (!at(p, GT_TK_RBRACE) && !at(p, GT_TK_EOF)) {
        char *fname;
        AstExpr *val;
        if (!at(p, GT_TK_IDENT)) {
            perr(p, cur(p), "结构体字面量期望字段名，实际是 %s", gt_tok_name((GtTok)cur(p)->kind));
            return NULL;
        }
        fname = dup_text(cur(p)->text);
        advance(p);
        if (!expect(p, GT_TK_COLON, ":")) {
            free(fname);
            return NULL;
        }
        val = parse_expr(p, 0);
        if (!val) {
            free(fname);
            return NULL;
        }
        e->u.slit.fnames = (char **)gt_xrealloc(e->u.slit.fnames, sizeof(char *) * (e->u.slit.nfields + 1));
        e->u.slit.vals = (AstExpr **)gt_xrealloc(e->u.slit.vals, sizeof(AstExpr *) * (e->u.slit.nfields + 1));
        e->u.slit.fnames[e->u.slit.nfields] = fname;
        e->u.slit.vals[e->u.slit.nfields++] = val;
        if (accept(p, GT_TK_COMMA)) continue;
        if (at(p, GT_TK_RBRACE)) break;
        if (cur(p)->starts_line) continue;
        perr(p, cur(p), "结构体字面量字段之间需要逗号或换行");
        return NULL;
    }
    if (!expect(p, GT_TK_RBRACE, "}")) return NULL;
    return e;
}

/* ---------------- 模式与 match ---------------- */

static AstPattern *new_pat(uint8_t kind, uint16_t line, uint16_t col) {
    AstPattern *p = (AstPattern *)gt_xcalloc(1, sizeof(AstPattern));
    p->kind = kind;
    p->line = line;
    p->col = col;
    return p;
}

static AstExpr *parse_pat_literal(Ps *p) {
    GtToken *t = cur(p);
    if (at(p, GT_TK_MINUS)) {
        AstExpr *e;
        advance(p);
        if (at(p, GT_TK_FLOAT)) {
            e = new_expr(AX_FLOAT, t->line, t->col);
            e->u.fval = -cur(p)->fval;
            advance(p);
            return e;
        }
        if (!at(p, GT_TK_INT)) {
            perr(p, cur(p), "期望整数，实际是 %s", gt_tok_name((GtTok)cur(p)->kind));
            return NULL;
        }
        e = new_expr(AX_INT, t->line, t->col);
        e->u.ival = (int64_t)(0 - (uint64_t)cur(p)->ival);
        advance(p);
        return e;
    }
    switch ((GtTok)t->kind) {
    case GT_TK_INT: {
        AstExpr *e = new_expr(AX_INT, t->line, t->col);
        e->u.ival = t->ival;
        advance(p);
        return e;
    }
    case GT_TK_FLOAT: {
        AstExpr *e = new_expr(AX_FLOAT, t->line, t->col);
        e->u.fval = t->fval;
        advance(p);
        return e;
    }
    case GT_TK_DECIMAL: {
        AstExpr *e = new_expr(AX_DECIMAL, t->line, t->col);
        e->u.dec = dup_text(t->text);
        advance(p);
        return e;
    }
    case GT_TK_ASMRAW: {
        AstExpr *e = new_expr(AX_ASM, t->line, t->col);
        e->u.dec = dup_text(t->text);
        advance(p);
        return e;
    }
    case GT_TK_TRUE:
    case GT_TK_FALSE: {
        AstExpr *e = new_expr(AX_BOOL, t->line, t->col);
        e->u.ival = (t->kind == GT_TK_TRUE);
        advance(p);
        return e;
    }
    case GT_TK_STRING: {
        AstExpr *e = new_expr(AX_STR, t->line, t->col);
        e->u.str = dup_text(t->text);
        advance(p);
        return e;
    }
    default:
        perr(p, t, "期望模式字面量，实际是 %s", gt_tok_name((GtTok)t->kind));
        return NULL;
    }
}

static AstPattern *parse_pattern_atom(Ps *p) {
    GtToken *t = cur(p);
    if (at(p, GT_TK_IDENT)) {
        char *name = dup_text(t->text);
        advance(p);
        if (strcmp(name, "_") == 0) {
            free(name);
            return new_pat(AP_WILD, t->line, t->col);
        }
        if (accept(p, GT_TK_COLONCOLON)) {
            AstPattern *pat;
            if (!at(p, GT_TK_IDENT)) {
                perr(p, cur(p), "期望变体名，实际是 %s", gt_tok_name((GtTok)cur(p)->kind));
                free(name);
                return NULL;
            }
            pat = new_pat(AP_VARIANT, t->line, t->col);
            pat->u.variant.ename = name;
            pat->u.variant.vname = dup_text(cur(p)->text);
            advance(p);
            if (accept(p, GT_TK_LPAREN)) {
                while (!at(p, GT_TK_RPAREN) && !at(p, GT_TK_EOF)) {
                    AstPattern *sub = parse_pattern(p);
                    if (!sub) return NULL;
                    pat->u.variant.args = (AstPattern **)gt_xrealloc(
                        pat->u.variant.args, sizeof(AstPattern *) * (pat->u.variant.nargs + 1));
                    pat->u.variant.args[pat->u.variant.nargs++] = sub;
                    if (!accept(p, GT_TK_COMMA)) break;
                }
                if (!expect(p, GT_TK_RPAREN, ")")) return NULL;
            }
            return pat;
        }
        if (at(p, GT_TK_LPAREN)) {
            if (strcmp(name, "Some") == 0 || strcmp(name, "Ok") == 0 || strcmp(name, "Err") == 0) {
                AstPattern *pat = new_pat(AP_VARIANT, t->line, t->col);
                pat->u.variant.vname = name;
                advance(p);
                while (!at(p, GT_TK_RPAREN) && !at(p, GT_TK_EOF)) {
                    AstPattern *sub = parse_pattern(p);
                    if (!sub) return NULL;
                    pat->u.variant.args = (AstPattern **)gt_xrealloc(
                        pat->u.variant.args, sizeof(AstPattern *) * (pat->u.variant.nargs + 1));
                    pat->u.variant.args[pat->u.variant.nargs++] = sub;
                    if (!accept(p, GT_TK_COMMA)) break;
                }
                if (!expect(p, GT_TK_RPAREN, ")")) return NULL;
                return pat;
            }
            perr_unsupported(p, "内建 Option/Result 模式（Some/None/Ok/Err）");
            free(name);
            return NULL;
        }
        if (strcmp(name, "None") == 0) {
            AstPattern *pat = new_pat(AP_VARIANT, t->line, t->col);
            pat->u.variant.vname = name;
            return pat;
        }
        {
            AstPattern *pat = new_pat(AP_BIND, t->line, t->col);
            pat->u.bind.name = name;
            return pat;
        }
    }
    if (at(p, GT_TK_INT) || at(p, GT_TK_FLOAT) || at(p, GT_TK_TRUE) || at(p, GT_TK_FALSE) ||
        at(p, GT_TK_STRING) || at(p, GT_TK_MINUS)) {
        AstExpr *lo = parse_pat_literal(p);
        AstPattern *pat;
        if (!lo) return NULL;
        if (accept(p, GT_TK_DOTDOT)) {
            AstExpr *hi = parse_pat_literal(p);
            if (!hi) return NULL;
            pat = new_pat(AP_RANGE, lo->line, lo->col);
            pat->u.range.lo = lo;
            pat->u.range.hi = hi;
            return pat;
        }
        pat = new_pat(AP_LIT, lo->line, lo->col);
        pat->u.lit = lo;
        return pat;
    }
    perr(p, t, "期望模式，实际是 %s", gt_tok_name((GtTok)t->kind));
    return NULL;
}

static AstPattern *parse_pattern(Ps *p) {
    AstPattern *first = parse_pattern_atom(p);
    if (!first) return NULL;
    if (!at(p, GT_TK_PIPE)) return first;
    {
        AstPattern *or_pat = new_pat(AP_OR, first->line, first->col);
        or_pat->u.orp.items = (AstPattern **)gt_xcalloc(1, sizeof(AstPattern *));
        or_pat->u.orp.items[0] = first;
        or_pat->u.orp.n = 1;
        while (accept(p, GT_TK_PIPE)) {
            AstPattern *a = parse_pattern_atom(p);
            if (!a) return NULL;
            or_pat->u.orp.items = (AstPattern **)gt_xrealloc(
                or_pat->u.orp.items, sizeof(AstPattern *) * (or_pat->u.orp.n + 1));
            or_pat->u.orp.items[or_pat->u.orp.n++] = a;
        }
        return or_pat;
    }
}

static void push_arm(AstExpr *e, AstPattern *pat, AstExpr *guard, AstStmt **body, uint32_t nbody,
                     uint8_t shared) {
    AstArm *a;
    e->u.match.arms = (AstArm *)gt_xrealloc(e->u.match.arms, sizeof(AstArm) * (e->u.match.narms + 1));
    a = &e->u.match.arms[e->u.match.narms++];
    memset(a, 0, sizeof(*a));
    a->pat = pat;
    a->guard = guard;
    a->body = body;
    a->nbody = nbody;
    a->shared_body = shared;
}

static AstExpr *parse_match_expr(Ps *p) {
    GtToken *kw = advance(p); /* match */
    AstExpr *e = new_expr(AX_MATCH, kw->line, kw->col);
    e->u.match.subj = parse_expr(p, 0);
    if (!e->u.match.subj) return NULL;
    if (!expect(p, GT_TK_LBRACE, "{")) return NULL;
    while (!at(p, GT_TK_RBRACE) && !at(p, GT_TK_EOF)) {
        AstPattern *pat = parse_pattern(p);
        AstExpr *guard = NULL;
        AstStmt *blk;
        AstStmt **body;
        uint32_t nbody;
        if (!pat) return NULL;
        if (accept(p, GT_TK_IF)) {
            guard = parse_expr(p, 0);
            if (!guard) return NULL;
        }
        if (!expect(p, GT_TK_FATARROW, "=>")) return NULL;
        if (at(p, GT_TK_LBRACE)) {
            blk = parse_block(p);
            if (!blk) return NULL;
            body = blk->u.block.body;
            nbody = blk->u.block.nbody;
            free(blk);
        } else {
            /* 单表达式分支体：pat => expr */
            AstExpr *ex = parse_expr(p, 0);
            AstStmt *one;
            if (!ex) return NULL;
            one = new_stmt(AS_EXPR, ex->line, ex->col);
            one->u.expr = ex;
            body = (AstStmt **)gt_xcalloc(1, sizeof(AstStmt *));
            body[0] = one;
            nbody = 1;
        }
        if (pat->kind == AP_OR) {
            uint32_t i;
            for (i = 0; i < pat->u.orp.n; i++) {
                push_arm(e, pat->u.orp.items[i], guard, body, nbody, i ? 1 : 0);
            }
            free(pat->u.orp.items);
            free(pat);
        } else {
            push_arm(e, pat, guard, body, nbody, 0);
        }
        accept(p, GT_TK_COMMA);
    }
    if (!expect(p, GT_TK_RBRACE, "}")) return NULL;
    return e;
}

/* 闭包：|a, b| 表达式 / |a: T| -> R { ... } / || expr / x => expr */
static uint32_t g_closure_seq;

static AstStmt *new_stmt(uint8_t kind, uint16_t line, uint16_t col);
static void push_stmt(AstStmt ***arr, uint32_t *n, AstStmt *s);

static AstExpr *parse_closure(Ps *p, const char *single_name) {
    GtToken *t = cur(p);
    AstExpr *e = new_expr(AX_CLOSURE, t->line, t->col);
    AstFunc *f = (AstFunc *)gt_xcalloc(1, sizeof(AstFunc));
    char nm[48];
    snprintf(nm, sizeof(nm), "closure_%u", ++g_closure_seq);
    f->name = dup_text(nm);
    f->line = t->line;
    f->is_closure = 1;
    {
        AstParam env;
        memset(&env, 0, sizeof(env));
        env.name = dup_text("__env");
        env.has_ty = 1;
        env.ty = ATY_I64;
        env.line = t->line;
        /* env 放在参数表末尾：命名函数作函数值调用时多出的实参在 ABI 上无害 */
        f->params = (AstParam *)gt_xmalloc(sizeof(AstParam));
        f->params[0] = env;
        f->nparams = 1;
    }
    if (single_name) {
        /* x => expr：单参数箭头函数 */
        AstParam prm;
        memset(&prm, 0, sizeof(prm));
        prm.name = dup_text(single_name);
        prm.line = t->line;
        f->params[0] = prm;
        f->params = (AstParam *)gt_xrealloc(f->params, sizeof(AstParam) * 2);
        f->nparams = 2;
        {
            AstParam env;
            memset(&env, 0, sizeof(env));
            env.name = dup_text("__env");
            env.has_ty = 1;
            env.ty = ATY_I64;
            env.line = t->line;
            f->params[1] = env;
        }
        advance(p); /* => */
    } else if (at(p, GT_TK_OROR)) {
        advance(p);
    } else {
        advance(p); /* | */
        f->nparams = 0;
        while (!at(p, GT_TK_PIPE) && !at(p, GT_TK_EOF)) {
            AstParam prm;
            memset(&prm, 0, sizeof(prm));
            if (!at(p, GT_TK_IDENT)) {
                perr(p, cur(p), "闭包参数期望名字，实际是 %s", gt_tok_name((GtTok)cur(p)->kind));
                return NULL;
            }
            prm.name = dup_text(cur(p)->text);
            prm.line = cur(p)->line;
            advance(p);
            if (accept(p, GT_TK_COLON)) {
                prm.ty = parse_type(p, &prm.tyname);
                prm.has_ty = 1;
                if (p->failed) return NULL;
            }
            f->params = (AstParam *)gt_xrealloc(f->params, sizeof(AstParam) * (f->nparams + 1));
            f->params[f->nparams++] = prm;
            if (!accept(p, GT_TK_COMMA)) break;
        }
        if (!expect(p, GT_TK_PIPE, "|")) return NULL;
        {
            AstParam env;
            memset(&env, 0, sizeof(env));
            env.name = dup_text("__env");
            env.has_ty = 1;
            env.ty = ATY_I64;
            env.line = t->line;
            f->params = (AstParam *)gt_xrealloc(f->params, sizeof(AstParam) * (f->nparams + 1));
            f->params[f->nparams++] = env;
        }
    }
    if (accept(p, GT_TK_ARROW)) {
        f->ret_ty = parse_type(p, &f->ret_tyname);
        f->has_ret = 1;
        if (p->failed) return NULL;
    }
    if (at(p, GT_TK_LBRACE)) {
        AstStmt *blk = parse_block(p);
        if (!blk) return NULL;
        f->body = blk->u.block.body;
        f->nbody = blk->u.block.nbody;
        free(blk);
    } else {
        AstExpr *ex = parse_expr(p, 0);
        AstStmt *st;
        if (!ex) return NULL;
        st = new_stmt(AS_EXPR, ex->line, ex->col);
        st->u.expr = ex;
        f->body = (AstStmt **)gt_xmalloc(sizeof(AstStmt *));
        f->body[0] = st;
        f->nbody = 1;
    }
    e->u.clos = f;
    return e;
}

static AstExpr *parse_postfix(Ps *p) {
    AstExpr *e = parse_primary(p);
    if (!e) return NULL;
    for (;;) {
        GtToken *t = cur(p);
        if (t->kind == GT_TK_LPAREN) {
            advance(p);
            e = parse_call(p, e, t);
            if (!e) return NULL;
            continue;
        }
        if (t->kind == GT_TK_LBRACE && e->kind == AX_IDENT && !t->starts_line &&
            is_struct_name(p, e->u.ident.name)) {
            e = parse_struct_lit(p, e);
            if (!e) return NULL;
            continue;
        }
        if (t->kind == GT_TK_LBRACKET) {
            GtToken *lb = advance(p);
            AstExpr *lo;
            if (at(p, GT_TK_DOTDOT)) {
                AstExpr *sl;
                advance(p);
                sl = new_expr(AX_SLICE, lb->line, lb->col);
                sl->u.slice.base = e;
                sl->u.slice.lo = NULL;
                if (at(p, GT_TK_RBRACKET)) sl->u.slice.hi = NULL;
                else {
                    sl->u.slice.hi = parse_expr(p, 0);
                    if (!sl->u.slice.hi) return NULL;
                }
                if (!expect(p, GT_TK_RBRACKET, "]")) return NULL;
                e = sl;
                continue;
            }
            lo = parse_expr(p, 0);
            if (!lo) return NULL;
            if (accept(p, GT_TK_DOTDOT)) {
                AstExpr *sl = new_expr(AX_SLICE, lb->line, lb->col);
                sl->u.slice.base = e;
                sl->u.slice.lo = lo;
                if (at(p, GT_TK_RBRACKET)) sl->u.slice.hi = NULL;
                else {
                    sl->u.slice.hi = parse_expr(p, 0);
                    if (!sl->u.slice.hi) return NULL;
                }
                if (!expect(p, GT_TK_RBRACKET, "]")) return NULL;
                e = sl;
                continue;
            }
            {
                AstExpr *ix = new_expr(AX_INDEX, lb->line, lb->col);
                ix->u.index.base = e;
                ix->u.index.index = lo;
                if (!expect(p, GT_TK_RBRACKET, "]")) return NULL;
                e = ix;
                continue;
            }
        }
        if (t->kind == GT_TK_DOT) {
            GtToken *dot = advance(p);
            AstExpr *f;
            if (at(p, GT_TK_INT)) {
                char nm[32];
                snprintf(nm, sizeof(nm), "_%lld", (long long)cur(p)->ival);
                f = new_expr(AX_FIELD, dot->line, dot->col);
                f->u.field.base = e;
                f->u.field.name = dup_text(nm);
                advance(p);
                e = f;
                continue;
            }
            if (!at(p, GT_TK_IDENT)) {
                perr(p, cur(p), "字段访问期望字段名，实际是 %s", gt_tok_name((GtTok)cur(p)->kind));
                return NULL;
            }
            f = new_expr(AX_FIELD, dot->line, dot->col);
            f->u.field.base = e;
            f->u.field.name = dup_text(cur(p)->text);
            advance(p);
            e = f;
            continue;
        }
        if (t->kind == GT_TK_QUESTIONDOT) {
            GtToken *qd = advance(p);
            AstExpr *oc;
            if (!at(p, GT_TK_IDENT)) {
                perr(p, cur(p), "?. 后期望字段名");
                return NULL;
            }
            oc = new_expr(AX_OPTCHAIN, qd->line, qd->col);
            oc->u.optc.base = e;
            oc->u.optc.name = dup_text(cur(p)->text);
            advance(p);
            e = oc;
            continue;
        }
        if (t->kind == GT_TK_QUESTION) {
            GtToken *qm = advance(p);
            AstExpr *tr = new_expr(AX_TRYPROP, qm->line, qm->col);
            tr->u.tryp.sub = e;
            e = tr;
            continue;
        }
        if (t->kind == GT_TK_COLONCOLON && e->kind == AX_IDENT) {
            GtToken *cc = advance(p);
            AstExpr *ev;
            if (!at(p, GT_TK_IDENT)) {
                perr(p, cur(p), "期望枚举变体名，实际是 %s", gt_tok_name((GtTok)cur(p)->kind));
                return NULL;
            }
            ev = new_expr(AX_ENUMVAL, cc->line, cc->col);
            ev->u.eval.ename = dup_text(e->u.ident.name);
            ev->u.eval.vname = dup_text(cur(p)->text);
            free_expr(e);
            advance(p);
            if (at(p, GT_TK_LPAREN)) {
                advance(p);
                while (!at(p, GT_TK_RPAREN) && !at(p, GT_TK_EOF)) {
                    AstExpr *a = parse_expr(p, 0);
                    if (!a) return NULL;
                    ev->u.eval.args = (AstExpr **)gt_xrealloc(
                        ev->u.eval.args, sizeof(AstExpr *) * (ev->u.eval.nargs + 1));
                    ev->u.eval.args[ev->u.eval.nargs++] = a;
                    if (!accept(p, GT_TK_COMMA)) break;
                }
                if (!expect(p, GT_TK_RPAREN, ")")) return NULL;
            }
            e = ev;
            continue;
        }
        if (t->kind == GT_TK_FATARROW) break;
        break;
    }
    return e;
}

static AstExpr *parse_unary(Ps *p) {
    GtToken *t = cur(p);
    if (t->kind == GT_TK_MINUS || t->kind == GT_TK_BANG || t->kind == GT_TK_TILDE) {
        AstExpr *e = new_expr(AX_UNARY, t->line, t->col);
        e->u.un.op = (t->kind == GT_TK_MINUS) ? AU_NEG : (t->kind == GT_TK_BANG ? AU_NOT : AU_BNOT);
        advance(p);
        e->u.un.sub = parse_unary(p);
        if (!e->u.un.sub) return NULL;
        return e;
    }
    if (t->kind == GT_TK_AMP) {
        /* 借用 &x / &mut x：当前实现按值透传（编译期借用标记未落地） */
        advance(p);
        if (at(p, GT_TK_MUT)) advance(p);
        return parse_unary(p);
    }
    return parse_postfix(p);
}

static AstExpr *parse_expr(Ps *p, int min_prec) {
    AstExpr *lhs = parse_unary(p);
    if (!lhs) return NULL;
    for (;;) {
        GtToken *t = cur(p);
        int prec = bin_prec((GtTok)t->kind);
        AstExpr *rhs;
        AstExpr *bin;
        if (prec == 0 || prec < min_prec) break;
        if (t->starts_line && is_line_breaker((GtTok)t->kind)) break;
        advance(p);
        /* ?? 右结合：a ?? b ?? c = a ?? (b ?? c) */
        rhs = parse_expr(p, t->kind == GT_TK_QUESTIONQUESTION ? prec : prec + 1);
        if (!rhs) return NULL;
        bin = new_expr(AX_BINARY, t->line, t->col);
        bin->u.bin.op = bin_op((GtTok)t->kind);
        bin->u.bin.l = lhs;
        bin->u.bin.r = rhs;
        lhs = bin;
    }
    /* 管道 l |> f / l |> f(a) → f(l) / f(l, a) */
    if (at(p, GT_TK_PIPE2) && min_prec <= 1) {
        while (at(p, GT_TK_PIPE2)) {
            GtToken *pt = advance(p);
            AstExpr *rhs = parse_unary(p);
            AstExpr *call;
            if (!rhs) return NULL;
            call = new_expr(AX_CALL, pt->line, pt->col);
            if (rhs->kind == AX_CALL) {
                uint32_t i, n = rhs->u.call.nargs;
                call->u.call.callee = rhs->u.call.callee;
                rhs->u.call.callee = NULL;
                call->u.call.args = (AstExpr **)gt_xmalloc(sizeof(AstExpr *) * (n + 1));
                call->u.call.args[0] = lhs;
                for (i = 0; i < n; i++) call->u.call.args[i + 1] = rhs->u.call.args[i];
                call->u.call.nargs = n + 1;
                free(rhs->u.call.args);
                free(rhs);
            } else {
                call->u.call.callee = rhs;
                call->u.call.args = (AstExpr **)gt_xmalloc(sizeof(AstExpr *));
                call->u.call.args[0] = lhs;
                call->u.call.nargs = 1;
            }
            lhs = call;
        }
    }
    /* x => expr：单参数箭头函数 */
    if (at(p, GT_TK_FATARROW) && min_prec == 0 && lhs->kind == AX_IDENT) {
        char *nm = dup_text(lhs->u.ident.name);
        free_expr(lhs);
        return parse_closure(p, nm);
    }
    if (min_prec == 0 && !p->no_cond_if && at(p, GT_TK_IF) && !cur(p)->starts_line) {
        GtToken *kw = advance(p);
        AstExpr *e = new_expr(AX_IF, kw->line, kw->col);
        AstExpr *cond = parse_expr(p, 0);
        AstExpr *els;
        AstStmt *s1, *s2;
        if (!cond) return NULL;
        if (!expect(p, GT_TK_ELSE, "else")) return NULL;
        els = parse_expr(p, 0);
        if (!els) return NULL;
        e->u.ifx.nbranch = 1;
        e->u.ifx.branches = (AstBranch *)gt_xcalloc(1, sizeof(AstBranch));
        e->u.ifx.branches[0].cond = cond;
        s1 = new_stmt(AS_EXPR, lhs->line, lhs->col);
        s1->u.expr = lhs;
        push_stmt(&e->u.ifx.branches[0].body, &e->u.ifx.branches[0].nbody, s1);
        e->u.ifx.has_else = 1;
        s2 = new_stmt(AS_EXPR, els->line, els->col);
        s2->u.expr = els;
        push_stmt(&e->u.ifx.else_body, &e->u.ifx.nelse, s2);
        return e;
    }
    return lhs;
}

/* ---------------- 语句 ---------------- */

static AstStmt *parse_stmt(Ps *p);

static AstStmt *parse_block(Ps *p) {
    AstStmt *blk = new_stmt(AS_BLOCK, cur(p)->line, cur(p)->col);
    if (!expect(p, GT_TK_LBRACE, "{")) return NULL;
    while (!at(p, GT_TK_RBRACE) && !at(p, GT_TK_EOF)) {
        AstStmt *s = parse_stmt(p);
        if (!s) return NULL;
        push_stmt(&blk->u.block.body, &blk->u.block.nbody, s);
        accept(p, GT_TK_SEMI);
    }
    if (!expect(p, GT_TK_RBRACE, "}")) return NULL;
    return blk;
}

/* 解析 if/elif/else 链的 else 部分，写入调用方给定的字段 */
static bool parse_else_chain(Ps *p, AstStmt ***else_body, uint32_t *nelse, uint8_t *has_else) {
    if (!at(p, GT_TK_ELIF) && !at(p, GT_TK_ELSE)) return true;
    if (accept(p, GT_TK_ELIF)) {
        AstStmt *chained;
        p->i--; /* 回退，交给递归处理 */
        chained = parse_if_stmt(p);
        if (!chained) return false;
        *has_else = 1;
        push_stmt(else_body, nelse, chained);
    } else {
        advance(p); /* else */
        if (at(p, GT_TK_IF)) {
            AstStmt *chained = parse_if_stmt(p);
            if (!chained) return false;
            *has_else = 1;
            push_stmt(else_body, nelse, chained);
        } else {
            AstStmt *blk = parse_block(p);
            if (!blk) return false;
            *else_body = blk->u.block.body;
            *nelse = blk->u.block.nbody;
            *has_else = 1;
            free(blk);
        }
    }
    return true;
}

static AstStmt *parse_if_stmt(Ps *p) {
    GtToken *kw = advance(p); /* if */
    AstStmt *s = new_stmt(AS_IF, kw->line, kw->col);
    if (at(p, GT_TK_LET)) {
        AstStmt *is;
        advance(p);
        is = new_stmt(AS_IFLET, kw->line, kw->col);
        is->u.iflet.pat = parse_pattern(p);
        if (!is->u.iflet.pat) return NULL;
        if (!expect(p, GT_TK_ASSIGN, "=")) return NULL;
        is->u.iflet.subj = parse_expr(p, 0);
        if (!is->u.iflet.subj) return NULL;
        {
            AstStmt *blk = parse_block(p);
            if (!blk) return NULL;
            is->u.iflet.body = blk->u.block.body;
            is->u.iflet.nbody = blk->u.block.nbody;
            free(blk);
        }
        if (!parse_else_chain(p, &is->u.iflet.else_body, &is->u.iflet.nelse, &is->u.iflet.has_else))
            return NULL;
        return is;
    }
    s->u.ifs.cond = parse_expr(p, 0);
    if (!s->u.ifs.cond) return NULL;
    {
        AstStmt *blk = parse_block(p);
        if (!blk) return NULL;
        s->u.ifs.body = blk->u.block.body;
        s->u.ifs.nbody = blk->u.block.nbody;
        free(blk);
    }
    if (!parse_else_chain(p, &s->u.ifs.else_body, &s->u.ifs.nelse, &s->u.ifs.has_else)) return NULL;
    return s;
}

static AstStmt *parse_stmt(Ps *p) {
    GtToken *t = cur(p);
    /* 标签循环：label: for/while ... */
    if (at(p, GT_TK_IDENT) && peek(p, 1)->kind == GT_TK_COLON &&
        (peek(p, 2)->kind == GT_TK_FOR || peek(p, 2)->kind == GT_TK_WHILE) &&
        peek(p, 1)->line == t->line) {
        char *label = dup_text(t->text);
        AstStmt *s;
        advance(p); /* ident */
        advance(p); /* : */
        s = parse_stmt(p);
        if (!s) {
            free(label);
            return NULL;
        }
        if (s->kind == AS_FOR) s->u.fors.label = label;
        else if (s->kind == AS_WHILE) s->u.whiles.label = label;
        else if (s->kind == AS_WHILELET) s->u.whilelet.label = label;
        else {
            perr(p, t, "标签只能用于 for/while 循环");
            free(label);
            return NULL;
        }
        return s;
    }
    switch ((GtTok)t->kind) {
    case GT_TK_LET: {
        AstStmt *s = new_stmt(AS_LET, t->line, t->col);
        advance(p);
        s->u.let.mut = accept(p, GT_TK_MUT) ? 1 : 0;
        if (at(p, GT_TK_LPAREN)) {
            AstStmt *ts = new_stmt(AS_LETTUP, t->line, t->col);
            ts->u.lettup.mut = s->u.let.mut;
            free(s);
            advance(p);
            for (;;) {
                if (!at(p, GT_TK_IDENT)) {
                    perr(p, cur(p), "元组解构期望变量名，实际是 %s", gt_tok_name((GtTok)cur(p)->kind));
                    return NULL;
                }
                ts->u.lettup.names = (char **)gt_xrealloc(ts->u.lettup.names,
                                                          sizeof(char *) * (ts->u.lettup.nnames + 1));
                ts->u.lettup.names[ts->u.lettup.nnames++] = dup_text(cur(p)->text);
                advance(p);
                if (accept(p, GT_TK_COMMA)) continue;
                break;
            }
            if (!expect(p, GT_TK_RPAREN, ")")) return NULL;
            if (ts->u.lettup.nnames < 2) {
                perr(p, t, "元组解构至少需要两个名字");
                return NULL;
            }
            if (!expect(p, GT_TK_ASSIGN, "=")) return NULL;
            ts->u.lettup.init = parse_expr(p, 0);
            return ts->u.lettup.init ? ts : NULL;
        }
        if (!at(p, GT_TK_IDENT)) {
            perr(p, cur(p), "期望变量名，实际是 %s", gt_tok_name((GtTok)cur(p)->kind));
            return NULL;
        }
        s->u.let.name = dup_text(cur(p)->text);
        advance(p);
        if (accept(p, GT_TK_COLON)) {
            s->u.let.ty = parse_type(p, &s->u.let.tyname);
            s->u.let.has_ty = 1;
            if (p->failed) return NULL;
        }
        if (!expect(p, GT_TK_ASSIGN, "=")) return NULL;
        s->u.let.init = parse_expr(p, 0);
        return s->u.let.init ? s : NULL;
    }
    case GT_TK_CONST: {
        AstStmt *s = new_stmt(AS_CONST, t->line, t->col);
        advance(p);
        if (!at(p, GT_TK_IDENT)) {
            perr(p, cur(p), "期望常量名");
            return NULL;
        }
        s->u.let.name = dup_text(cur(p)->text);
        advance(p);
        if (accept(p, GT_TK_COLON)) {
            s->u.let.ty = parse_type(p, &s->u.let.tyname);
            s->u.let.has_ty = 1;
            if (p->failed) return NULL;
        }
        if (!expect(p, GT_TK_ASSIGN, "=")) return NULL;
        s->u.let.init = parse_expr(p, 0);
        s->u.let.is_const = 1;
        return s->u.let.init ? s : NULL;
    }
    case GT_TK_IF:
        return parse_if_stmt(p);
    case GT_TK_WHILE: {
        AstStmt *s = new_stmt(AS_WHILE, t->line, t->col);
        advance(p);
        if (at(p, GT_TK_LET)) {
            AstStmt *ws = new_stmt(AS_WHILELET, t->line, t->col);
            advance(p);
            ws->u.whilelet.pat = parse_pattern(p);
            if (!ws->u.whilelet.pat) return NULL;
            if (!expect(p, GT_TK_ASSIGN, "=")) return NULL;
            ws->u.whilelet.subj = parse_expr(p, 0);
            if (!ws->u.whilelet.subj) return NULL;
            {
                AstStmt *blk = parse_block(p);
                if (!blk) return NULL;
                ws->u.whilelet.body = blk->u.block.body;
                ws->u.whilelet.nbody = blk->u.block.nbody;
                free(blk);
            }
            return ws;
        }
        s->u.whiles.cond = parse_expr(p, 0);
        if (!s->u.whiles.cond) return NULL;
        {
            AstStmt *blk = parse_block(p);
            if (!blk) return NULL;
            s->u.whiles.body = blk->u.block.body;
            s->u.whiles.nbody = blk->u.block.nbody;
            free(blk);
        }
        return s;
    }
    case GT_TK_LOOP: {
        AstStmt *s = new_stmt(AS_LOOP, t->line, t->col);
        advance(p);
        if (!at(p, GT_TK_LBRACE)) {
            s->u.loops.count = parse_expr(p, 0);
            if (!s->u.loops.count) return NULL;
        }
        {
            AstStmt *blk = parse_block(p);
            if (!blk) return NULL;
            s->u.loops.body = blk->u.block.body;
            s->u.loops.nbody = blk->u.block.nbody;
            free(blk);
        }
        return s;
    }
    case GT_TK_FOR: {
        AstStmt *s = new_stmt(AS_FOR, t->line, t->col);
        advance(p);
        if (!at(p, GT_TK_IDENT)) {
            perr(p, cur(p), "期望循环变量名");
            return NULL;
        }
        s->u.fors.var = dup_text(cur(p)->text);
        advance(p);
        if (!expect(p, GT_TK_IN, "in")) return NULL;
        s->u.fors.lo = parse_expr(p, 0);
        if (!s->u.fors.lo) return NULL;
        if (accept(p, GT_TK_DOTDOT)) {
            s->u.fors.hi = parse_expr(p, 0);
            if (!s->u.fors.hi) return NULL;
        }
        {
            AstStmt *blk = parse_block(p);
            if (!blk) return NULL;
            s->u.fors.body = blk->u.block.body;
            s->u.fors.nbody = blk->u.block.nbody;
            free(blk);
        }
        if (accept(p, GT_TK_ELSE)) {
            AstStmt *blk = parse_block(p);
            if (!blk) return NULL;
            s->u.fors.else_body = blk->u.block.body;
            s->u.fors.nelse = blk->u.block.nbody;
            free(blk);
        }
        return s;
    }
    case GT_TK_RETURN: {
        AstStmt *s = new_stmt(AS_RETURN, t->line, t->col);
        advance(p);
        if (!at(p, GT_TK_RBRACE) && !at(p, GT_TK_SEMI) && !at(p, GT_TK_EOF) &&
            cur(p)->line == t->line) {
            s->u.ret.value = parse_expr(p, 0);
            if (!s->u.ret.value) return NULL;
            s->u.ret.has = 1;
        }
        return s;
    }
    case GT_TK_BREAK:
    case GT_TK_CONTINUE: {
        AstStmt *s = new_stmt(t->kind == GT_TK_BREAK ? AS_BREAK : AS_CONTINUE, t->line, t->col);
        advance(p);
        if (at(p, GT_TK_IDENT)) {
            s->u.jump.label = dup_text(cur(p)->text);
            advance(p);
        }
        return s;
    }
    case GT_TK_DO: {
        AstStmt *s = new_stmt(AS_DOWHILE, t->line, t->col);
        advance(p);
        {
            AstStmt *blk = parse_block(p);
            if (!blk) return NULL;
            s->u.dowhile.body = blk->u.block.body;
            s->u.dowhile.nbody = blk->u.block.nbody;
            free(blk);
        }
        if (!expect(p, GT_TK_WHILE, "while")) return NULL;
        s->u.dowhile.cond = parse_expr(p, 0);
        return s->u.dowhile.cond ? s : NULL;
    }
    case GT_TK_THROW:
    case GT_TK_RAISE: {
        AstStmt *s = new_stmt(AS_THROW, t->line, t->col);
        advance(p);
        s->u.throwx = parse_expr(p, 0);
        return s->u.throwx ? s : NULL;
    }
    case GT_TK_TRY: {
        AstStmt *s = new_stmt(AS_TRY, t->line, t->col);
        AstStmt *blk;
        advance(p);
        blk = parse_block(p);
        if (!blk) return NULL;
        s->u.tryx.body = blk->u.block.body;
        s->u.tryx.nbody = blk->u.block.nbody;
        free(blk);
        if (accept(p, GT_TK_EXPT) || accept(p, GT_TK_EXCEPT)) {
            if (at(p, GT_TK_IDENT)) {
                s->u.tryx.bind = dup_text(cur(p)->text);
                advance(p);
            }
            if (accept(p, GT_TK_IF)) {
                /* 守卫：解析后丢弃（当前实现不参与分支选择） */
                AstExpr *guard = parse_expr(p, 0);
                if (!guard) return NULL;
                free_expr(guard);
            }
            blk = parse_block(p);
            if (!blk) return NULL;
            s->u.tryx.expt_body = blk->u.block.body;
            s->u.tryx.nexpt = blk->u.block.nbody;
            s->u.tryx.has_expt = 1;
            free(blk);
        }
        if (accept(p, GT_TK_FILY) || accept(p, GT_TK_FINALLY)) {
            blk = parse_block(p);
            if (!blk) return NULL;
            s->u.tryx.fily_body = blk->u.block.body;
            s->u.tryx.nfily = blk->u.block.nbody;
            s->u.tryx.has_fily = 1;
            free(blk);
        }
        if (!s->u.tryx.has_expt && !s->u.tryx.has_fily) {
            perr(p, t, "try 需要 expt 或 fily 分支");
            return NULL;
        }
        return s;
    }
    case GT_TK_EXTERN:
        perr_unsupported(p, "extern 块");
        return NULL;
    case GT_TK_STRUCT:
    case GT_TK_ENUM:
    case GT_TK_TRAIT:
    case GT_TK_IMPL:
        perr_unsupported(p, "块内声明（struct/enum/trait/impl 仅允许在顶层）");
        return NULL;
    case GT_TK_FN: {
        /* 嵌套函数：提升到顶层（不捕获外层局部变量，文档 7.2） */
        AstStmt *noop = new_stmt(AS_BLOCK, t->line, t->col);
        AstFunc *f = parse_fn(p);
        if (!f) return NULL;
        if (p->prog) {
            uint32_t k;
            for (k = 0; k < p->prog->nfuncs; k++) {
                if (strcmp(p->prog->funcs[k]->name, f->name) == 0) {
                    perr(p, t, "嵌套函数 `%s` 与已有函数同名", f->name);
                    return NULL;
                }
            }
            push_func(p->prog, f);
        }
        return noop;
    }
    case GT_TK_LBRACE:
        return parse_block(p);
    default:
        break;
    }
    /* defer：上下文关键字（文档 6.10） */
    if (at(p, GT_TK_IDENT) && strcmp(t->text, "defer") == 0 && peek(p, 1)->kind != GT_TK_ASSIGN &&
        peek(p, 1)->kind != GT_TK_LPAREN && peek(p, 1)->kind != GT_TK_DOT &&
        peek(p, 1)->kind != GT_TK_COLONEQ) {
        AstStmt *s = new_stmt(AS_DEFER, t->line, t->col);
        advance(p);
        s->u.deferx = parse_expr(p, 0);
        return s->u.deferx ? s : NULL;
    }
    /* go 表达式：当前实现为同步执行（无真实线程） */
    if (at(p, GT_TK_IDENT) && strcmp(t->text, "go") == 0 && peek(p, 1)->kind != GT_TK_ASSIGN &&
        peek(p, 1)->kind != GT_TK_LPAREN) {
        AstStmt *s;
        advance(p);
        s = new_stmt(AS_EXPR, t->line, t->col);
        s->u.expr = parse_expr(p, 0);
        return s->u.expr ? s : NULL;
    }
    /* with 资源绑定：展开为 let name = expr; { body }（文档 6.11） */
    if (at(p, GT_TK_IDENT) && strcmp(t->text, "with") == 0) {
        AstStmt *wrap = new_stmt(AS_BLOCK, t->line, t->col);
        AstStmt *letst;
        AstExpr *init;
        AstStmt *blk;
        advance(p);
        init = parse_expr(p, 0);
        if (!init) return NULL;
        letst = new_stmt(AS_LET, t->line, t->col);
        letst->u.let.mut = 1;
        if (accept(p, GT_TK_AS)) {
            if (!at(p, GT_TK_IDENT)) {
                perr(p, cur(p), "with ... as 后期望绑定名");
                return NULL;
            }
            letst->u.let.name = dup_text(cur(p)->text);
            advance(p);
        } else {
            letst->u.let.name = dup_text("__with");
        }
        letst->u.let.init = init;
        push_stmt(&wrap->u.block.body, &wrap->u.block.nbody, letst);
        blk = parse_block(p);
        if (!blk) return NULL;
        {
            uint32_t k;
            for (k = 0; k < blk->u.block.nbody; k++) {
                push_stmt(&wrap->u.block.body, &wrap->u.block.nbody, blk->u.block.body[k]);
            }
            free(blk->u.block.body);
            free(blk);
        }
        return wrap;
    }
    /* asm { ... }：交给内嵌 NASM 子集汇编器生成机器码 */
    if (at(p, GT_TK_ASMRAW)) {
        AstStmt *s = new_stmt(AS_ASM, t->line, t->col);
        s->u.asmtext = dup_text(t->text);
        advance(p);
        return s;
    }
    /* 表达式语句 / 赋值 / := 推导声明 */
    if (at(p, GT_TK_IDENT) && peek(p, 1)->kind == GT_TK_COLONEQ) {
        AstStmt *s = new_stmt(AS_LET, t->line, t->col);
        s->u.let.mut = 1;
        s->u.let.name = dup_text(t->text);
        advance(p);
        advance(p);
        s->u.let.init = parse_expr(p, 0);
        return s->u.let.init ? s : NULL;
    }
    /* 多重赋值 a, b = b, a（左侧只能是多个标识符） */
    if (at(p, GT_TK_IDENT) && peek(p, 1)->kind == GT_TK_COMMA) {
        uint32_t k = 0;
        while (peek(p, k)->kind == GT_TK_IDENT && peek(p, k + 1)->kind == GT_TK_COMMA) k += 2;
        if (k > 0 && peek(p, k)->kind == GT_TK_IDENT && peek(p, k + 1)->kind == GT_TK_ASSIGN) {
            AstStmt *s = new_stmt(AS_MULTI, t->line, t->col);
            for (;;) {
                s->u.multi.names =
                    (char **)gt_xrealloc(s->u.multi.names, sizeof(char *) * (s->u.multi.nnames + 1));
                s->u.multi.names[s->u.multi.nnames++] = dup_text(cur(p)->text);
                advance(p);
                if (!accept(p, GT_TK_COMMA)) break;
            }
            if (!expect(p, GT_TK_ASSIGN, "=")) return NULL;
            for (;;) {
                AstExpr *v = parse_expr(p, 0);
                if (!v) return NULL;
                s->u.multi.vals =
                    (AstExpr **)gt_xrealloc(s->u.multi.vals, sizeof(AstExpr *) * (s->u.multi.nvals + 1));
                s->u.multi.vals[s->u.multi.nvals++] = v;
                if (!accept(p, GT_TK_COMMA)) break;
            }
            return s;
        }
    }
    {
        AstExpr *e = parse_expr(p, 0);
        GtToken *op;
        if (!e) return NULL;
        op = cur(p);
        if (op->kind == GT_TK_ASSIGN || op->kind == GT_TK_PLUSEQ || op->kind == GT_TK_MINUSEQ ||
            op->kind == GT_TK_STAREQ || op->kind == GT_TK_SLASHEQ || op->kind == GT_TK_PERCENTEQ ||
            op->kind == GT_TK_AMPEQ || op->kind == GT_TK_PIPEEQ || op->kind == GT_TK_CARETEQ ||
            op->kind == GT_TK_SHLEQ || op->kind == GT_TK_SHREQ || op->kind == GT_TK_PLUSPLUS ||
            op->kind == GT_TK_MINUSMINUS) {
            AstStmt *s;
            if (e->kind == AX_IDENT) {
                s = new_stmt(AS_ASSIGN, op->line, op->col);
                s->u.assign.name = dup_text(e->u.ident.name);
                free_expr(e);
            } else if (e->kind == AX_FIELD && e->u.field.base->kind == AX_IDENT) {
                s = new_stmt(AS_ASSIGN, op->line, op->col);
                s->u.assign.name = dup_text(e->u.field.base->u.ident.name);
                s->u.assign.field = dup_text(e->u.field.name);
                free_expr(e);
            } else if (e->kind == AX_INDEX && e->u.index.base->kind == AX_IDENT) {
                s = new_stmt(AS_ASSIGN, op->line, op->col);
                s->u.assign.name = dup_text(e->u.index.base->u.ident.name);
                s->u.assign.index = e->u.index.index;
                e->u.index.index = NULL;
                free_expr(e);
            } else {
                perr(p, op, "赋值左侧必须是变量或变量字段（下标赋值暂不支持）");
                return NULL;
            }
            if (op->kind == GT_TK_PLUSPLUS || op->kind == GT_TK_MINUSMINUS) {
                s->u.assign.inc = (op->kind == GT_TK_PLUSPLUS) ? 1 : (uint8_t)-1;
                advance(p);
                return s;
            }
            s->u.assign.op = op->kind;
            advance(p);
            s->u.assign.value = parse_expr(p, 0);
            if (!s->u.assign.value) return NULL;
            return s;
        }
        {
            AstStmt *s = new_stmt(AS_EXPR, e->line, e->col);
            s->u.expr = e;
            return s;
        }
    }
}

/* ---------------- 顶层 ---------------- */

static AstFunc *parse_fn(Ps *p) {
    GtToken *kw = advance(p); /* fn */
    uint32_t gbase = p->ngenerics;
    AstFunc *f = (AstFunc *)gt_xcalloc(1, sizeof(AstFunc));
    f->line = kw->line;
    if (!at(p, GT_TK_IDENT)) {
        perr(p, cur(p), "期望函数名");
        free(f);
        return NULL;
    }
    f->name = dup_text(cur(p)->text);
    advance(p);
    if (at(p, GT_TK_LBRACKET)) {
        /* 泛型参数 [T, U: Trait]：记录名字，函数体内按 Unknown 处理 */
        advance(p);
        while (!at(p, GT_TK_RBRACKET) && !at(p, GT_TK_EOF)) {
            if (at(p, GT_TK_IDENT)) {
                push_generic(p, cur(p)->text);
                advance(p);
            } else {
                advance(p);
            }
        }
        if (!expect(p, GT_TK_RBRACKET, "]")) {
            free(f->name);
            free(f);
            return NULL;
        }
    }
    if (!expect(p, GT_TK_LPAREN, "(")) {
        free(f->name);
        free(f);
        return NULL;
    }
    while (!at(p, GT_TK_RPAREN)) {
        AstParam prm;
        memset(&prm, 0, sizeof(prm));
        if (!at(p, GT_TK_IDENT)) {
            perr(p, cur(p), "期望参数名");
            free(f->name);
            free(f);
            return NULL;
        }
        prm.name = dup_text(cur(p)->text);
        prm.line = cur(p)->line;
        advance(p);
        if (accept(p, GT_TK_COLON)) {
            prm.ty = parse_type(p, &prm.tyname);
            prm.has_ty = 1;
            if (p->failed) {
                free(prm.name);
                free(f->name);
                free(f);
                return NULL;
            }
        }
        if (at(p, GT_TK_ASSIGN)) {
            perr_unsupported(p, "参数默认值");
            free(prm.name);
            free(f->name);
            free(f);
            return NULL;
        }
        f->params = (AstParam *)gt_xrealloc(f->params, sizeof(AstParam) * (f->nparams + 1));
        f->params[f->nparams++] = prm;
        if (!accept(p, GT_TK_COMMA)) break;
    }
    if (!expect(p, GT_TK_RPAREN, ")")) {
        free(f->name);
        return NULL;
    }
    if (accept(p, GT_TK_ARROW)) {
        f->ret_ty = parse_type(p, &f->ret_tyname);
        f->has_ret = 1;
        if (p->failed) return NULL;
    }
    if (at(p, GT_TK_WHERE)) {
        /* where T: Trait 约束：跳过（单态化在值层面已宽松处理） */
        while (!at(p, GT_TK_LBRACE) && !at(p, GT_TK_EOF) && !cur(p)->starts_line) advance(p);
    }
    {
        AstStmt *blk = parse_block(p);
        if (!blk) return NULL;
        f->body = blk->u.block.body;
        f->nbody = blk->u.block.nbody;
        free(blk);
    }
    pop_generics(p, gbase);
    return f;
}

static AstStruct *parse_struct(Ps *p) {
    GtToken *kw = advance(p); /* struct */
    AstStruct *s = (AstStruct *)gt_xcalloc(1, sizeof(AstStruct));
    s->line = kw->line;
    if (!at(p, GT_TK_IDENT)) {
        perr(p, cur(p), "期望结构体名");
        free(s);
        return NULL;
    }
    s->name = dup_text(cur(p)->text);
    advance(p);
    if (at(p, GT_TK_LBRACKET)) {
        /* 泛型结构体 [T]：字段类型中的 T 按 Unknown 放行 */
        advance(p);
        while (!at(p, GT_TK_RBRACKET) && !at(p, GT_TK_EOF)) {
            if (at(p, GT_TK_IDENT)) {
                push_generic(p, cur(p)->text);
                advance(p);
            } else {
                advance(p);
            }
        }
        accept(p, GT_TK_RBRACKET);
    }
    if (!expect(p, GT_TK_LBRACE, "{")) return s;
    while (!at(p, GT_TK_RBRACE) && !at(p, GT_TK_EOF)) {
        AstStructField f;
        uint32_t k;
        memset(&f, 0, sizeof(f));
        if (!at(p, GT_TK_IDENT)) {
            perr(p, cur(p), "期望字段名，实际是 %s", gt_tok_name((GtTok)cur(p)->kind));
            return s;
        }
        f.name = dup_text(cur(p)->text);
        f.line = cur(p)->line;
        f.ty = ATY_I64;
        advance(p);
        if (accept(p, GT_TK_COLON)) {
            f.ty = parse_type(p, &f.tyname);
            if (p->failed) {
                free(f.name);
                free(f.tyname);
                return s;
            }
        }
        for (k = 0; k < s->nfields; k++) {
            if (strcmp(s->fields[k].name, f.name) == 0) {
                perr(p, cur(p), "结构体 `%s` 字段 `%s` 重复定义", s->name, f.name);
                free(f.name);
                free(f.tyname);
                return s;
            }
        }
        s->fields = (AstStructField *)gt_xrealloc(s->fields, sizeof(AstStructField) * (s->nfields + 1));
        s->fields[s->nfields++] = f;
        if (accept(p, GT_TK_COMMA)) continue;
        if (at(p, GT_TK_RBRACE)) break;
        if (cur(p)->starts_line) continue;
        perr(p, cur(p), "结构体字段之间需要逗号或换行");
        return s;
    }
    if (!expect(p, GT_TK_RBRACE, "}")) return s;
    if (s->nfields == 0) {
        perr(p, kw, "结构体 `%s` 至少要有一个字段", s->name);
    }
    return s;
}

static AstEnum *parse_enum(Ps *p) {
    GtToken *kw = advance(p); /* enum */
    AstEnum *e = (AstEnum *)gt_xcalloc(1, sizeof(AstEnum));
    e->line = kw->line;
    if (!at(p, GT_TK_IDENT)) {
        perr(p, cur(p), "期望枚举名");
        free(e);
        return NULL;
    }
    e->name = dup_text(cur(p)->text);
    advance(p);
    if (at(p, GT_TK_LBRACKET)) {
        advance(p);
        while (!at(p, GT_TK_RBRACKET) && !at(p, GT_TK_EOF)) {
            if (at(p, GT_TK_IDENT)) {
                push_generic(p, cur(p)->text);
                advance(p);
            } else {
                advance(p);
            }
        }
        accept(p, GT_TK_RBRACKET);
    }
    if (!expect(p, GT_TK_LBRACE, "{")) return e;
    while (!at(p, GT_TK_RBRACE) && !at(p, GT_TK_EOF)) {
        AstVariant v;
        uint32_t k;
        memset(&v, 0, sizeof(v));
        if (!at(p, GT_TK_IDENT)) {
            perr(p, cur(p), "期望变体名，实际是 %s", gt_tok_name((GtTok)cur(p)->kind));
            return e;
        }
        v.name = dup_text(cur(p)->text);
        v.line = cur(p)->line;
        advance(p);
        if (accept(p, GT_TK_LPAREN)) {
            while (!at(p, GT_TK_RPAREN) && !at(p, GT_TK_EOF)) {
                uint8_t ty;
                char *tyname = NULL;
                ty = parse_type(p, &tyname);
                if (p->failed) return e;
                v.ptys = (uint8_t *)gt_xrealloc(v.ptys, v.nparams + 1);
                v.ptynames = (char **)gt_xrealloc(v.ptynames, sizeof(char *) * (v.nparams + 1));
                v.ptys[v.nparams] = ty;
                v.ptynames[v.nparams] = tyname;
                v.nparams++;
                if (!accept(p, GT_TK_COMMA)) break;
            }
            if (!expect(p, GT_TK_RPAREN, ")")) return e;
        }
        for (k = 0; k < e->nvariants; k++) {
            if (strcmp(e->variants[k].name, v.name) == 0) {
                perr(p, cur(p), "枚举 `%s` 变体 `%s` 重复定义", e->name, v.name);
                return e;
            }
        }
        e->variants = (AstVariant *)gt_xrealloc(e->variants, sizeof(AstVariant) * (e->nvariants + 1));
        e->variants[e->nvariants++] = v;
        if (accept(p, GT_TK_COMMA)) continue;
        if (at(p, GT_TK_RBRACE)) break;
        if (cur(p)->starts_line) continue;
        perr(p, cur(p), "枚举变体之间需要逗号或换行");
        return e;
    }
    if (!expect(p, GT_TK_RBRACE, "}")) return e;
    if (e->nvariants == 0) perr(p, kw, "枚举 `%s` 至少要有一个变体", e->name);
    return e;
}

static AstConst *parse_global_const(Ps *p) {
    GtToken *kw = advance(p); /* const */
    AstConst *c = (AstConst *)gt_xcalloc(1, sizeof(AstConst));
    c->line = kw->line;
    if (!at(p, GT_TK_IDENT)) {
        perr(p, cur(p), "期望常量名");
        free(c);
        return NULL;
    }
    c->name = dup_text(cur(p)->text);
    advance(p);
    if (accept(p, GT_TK_COLON)) {
        c->ty = parse_type(p, &c->tyname);
        c->has_ty = 1;
        if (p->failed) return NULL;
    }
    if (!expect(p, GT_TK_ASSIGN, "=")) return NULL;
    c->init = parse_expr(p, 0);
    return c->init ? c : NULL;
}

static void parse_import(Ps *p) {
    advance(p); /* import */
    if (accept(p, GT_TK_IDENT) && strcmp(p->t->items[p->i - 1].text ? p->t->items[p->i - 1].text : "", "c") == 0) {
        if (accept(p, GT_TK_STRING)) {
            if (accept(p, GT_TK_AS)) accept(p, GT_TK_IDENT);
            return;
        }
    }
    while (!at(p, GT_TK_EOF) && !at(p, GT_TK_SEMI) && !cur(p)->starts_line) {
        if (at(p, GT_TK_IDENT) || at(p, GT_TK_DOT) || at(p, GT_TK_COLONCOLON) || at(p, GT_TK_STRING)) {
            advance(p);
            continue;
        }
        break;
    }
    if (accept(p, GT_TK_AS)) accept(p, GT_TK_IDENT);
    accept(p, GT_TK_SEMI);
}

/* impl 块：impl Type { fn m(self, ...) {...} } / impl Trait for Type { ... }
 * 方法以限定名 `Type.m` 注册为普通函数，第一个参数为 self。 */
static void parse_impl(Ps *p) {
    char *tyname;
    advance(p); /* impl */
    if (at(p, GT_TK_LBRACKET)) {
        int depth = 0;
        while (!at(p, GT_TK_EOF)) {
            if (at(p, GT_TK_LBRACKET)) depth++;
            else if (at(p, GT_TK_RBRACKET)) {
                depth--;
                if (depth == 0) {
                    advance(p);
                    break;
                }
            }
            advance(p);
        }
    }
    if (!at(p, GT_TK_IDENT)) {
        perr(p, cur(p), "impl 后期望类型名");
        return;
    }
    tyname = dup_text(cur(p)->text);
    advance(p);
    if (accept(p, GT_TK_FOR)) {
        char *traitname = tyname;
        if (!at(p, GT_TK_IDENT)) {
            perr(p, cur(p), "for 后期望类型名");
            free(tyname);
            return;
        }
        tyname = dup_text(cur(p)->text);
        advance(p);
        {
            AstImpl *im = (AstImpl *)gt_xcalloc(1, sizeof(AstImpl));
            im->trait_name = traitname;
            im->type_name = dup_text(tyname);
            im->line = cur(p)->line;
            p->prog->impls =
                (AstImpl **)gt_xrealloc(p->prog->impls, sizeof(AstImpl *) * (p->prog->nimpls + 1));
            p->prog->impls[p->prog->nimpls++] = im;
        }
    } else {
        AstImpl *im = (AstImpl *)gt_xcalloc(1, sizeof(AstImpl));
        im->trait_name = NULL;
        im->type_name = dup_text(tyname);
        im->line = cur(p)->line;
        p->prog->impls = (AstImpl **)gt_xrealloc(p->prog->impls, sizeof(AstImpl *) * (p->prog->nimpls + 1));
        p->prog->impls[p->prog->nimpls++] = im;
    }
    if (!expect(p, GT_TK_LBRACE, "{")) {
        free(tyname);
        return;
    }
    while (!at(p, GT_TK_RBRACE) && !at(p, GT_TK_EOF)) {
        if (accept(p, GT_TK_SEMI)) continue;
        if (at(p, GT_TK_FN)) {
            AstFunc *f = parse_fn(p);
            char qname[256];
            if (!f) {
                free(tyname);
                return;
            }
            snprintf(qname, sizeof(qname), "%s.%s", tyname, f->name);
            free(f->name);
            f->name = dup_text(qname);
            if (f->nparams > 0 && !f->params[0].has_ty) {
                f->params[0].has_ty = 1;
                f->params[0].ty = ATY_OTHER;
                f->params[0].tyname = dup_text(tyname);
            }
            push_func(p->prog, f);
            continue;
        }
        if (at(p, GT_TK_IDENT) && strcmp(cur(p)->text, "type") == 0) {
            advance(p);
            if (at(p, GT_TK_IDENT)) advance(p);
            if (accept(p, GT_TK_ASSIGN)) {
                char *sub = NULL;
                parse_type(p, &sub);
                free(sub);
            }
            continue;
        }
        perr(p, cur(p), "impl 块内只允许 fn / type");
        free(tyname);
        return;
    }
    if (!expect(p, GT_TK_RBRACE, "}")) {
        free(tyname);
        return;
    }
    free(tyname);
}

/* trait 块：记录 trait 名与方法签名（用于 dyn 动态分发表） */
static void parse_trait(Ps *p) {
    int depth = 0;
    AstTrait *tr;
    advance(p); /* trait */
    if (!at(p, GT_TK_IDENT)) return;
    tr = (AstTrait *)gt_xcalloc(1, sizeof(AstTrait));
    tr->name = dup_text(cur(p)->text);
    tr->line = cur(p)->line;
    advance(p);
    p->prog->traits = (AstTrait **)gt_xrealloc(p->prog->traits, sizeof(AstTrait *) * (p->prog->ntraits + 1));
    p->prog->traits[p->prog->ntraits++] = tr;
    if (accept(p, GT_TK_COLON)) {
        while (at(p, GT_TK_IDENT) || at(p, GT_TK_COMMA)) advance(p);
    }
    if (!expect(p, GT_TK_LBRACE, "{")) return;
    depth = 1;
    while (!at(p, GT_TK_EOF) && depth > 0) {
        if (at(p, GT_TK_FN) && depth == 1) {
            advance(p);
            if (at(p, GT_TK_IDENT)) {
                tr->methods =
                    (char **)gt_xrealloc(tr->methods, sizeof(char *) * (tr->nmethods + 1));
                tr->methods[tr->nmethods++] = dup_text(cur(p)->text);
                advance(p);
            }
            continue;
        }
        if (at(p, GT_TK_LBRACE)) depth++;
        else if (at(p, GT_TK_RBRACE)) depth--;
        advance(p);
    }
}

AstProgram *gt_parse_program(const char *name, const GtTokens *toks, int *errors) {
    Ps p;
    AstProgram *prog = (AstProgram *)gt_xcalloc(1, sizeof(AstProgram));
    memset(&p, 0, sizeof(p));
    p.name = name ? name : "<source>";
    p.t = toks;
    p.prog = prog;
    if (errors) *errors = 0;

    /* 预扫描顶层结构体名：用于在表达式层区分 `Name { ... }` 与普通块 */
    {
        uint32_t i;
        for (i = 0; i + 1 < toks->count; i++) {
            if (toks->items[i].kind == GT_TK_STRUCT && toks->items[i + 1].kind == GT_TK_IDENT) {
                remember_struct_name(&p, toks->items[i + 1].text);
            }
        }
    }

    while (!p.failed && !at(&p, GT_TK_EOF)) {
        if (accept(&p, GT_TK_SEMI)) continue;
        if (accept(&p, GT_TK_PUB)) continue;
        if (at(&p, GT_TK_AT)) {
            /* @derive(...) 等属性：跳过整行 */
            while (!at(&p, GT_TK_EOF) && (!cur(&p)->starts_line || at(&p, GT_TK_AT))) advance(&p);
            accept(&p, GT_TK_SEMI);
            continue;
        }
        if (at(&p, GT_TK_IMPORT)) {
            parse_import(&p);
            if (p.failed) break;
            continue;
        }
        if (at(&p, GT_TK_FN)) {
            AstFunc *f = parse_fn(&p);
            if (!f) break;
            push_func(prog, f);
            continue;
        }
        if (at(&p, GT_TK_STRUCT)) {
            AstStruct *st = parse_struct(&p);
            if (!st) break;
            push_struct(prog, st);
            continue;
        }
        if (at(&p, GT_TK_ENUM)) {
            AstEnum *en = parse_enum(&p);
            if (!en) break;
            push_enum(prog, en);
            continue;
        }
        if (at(&p, GT_TK_CONST)) {
            AstConst *c = parse_global_const(&p);
            if (!c) break;
            push_const(prog, c);
            continue;
        }
        if (at(&p, GT_TK_EXTERN)) {
            perr_unsupported(&p, "extern 块");
            break;
        }
        if (at(&p, GT_TK_TRAIT)) {
            parse_trait(&p);
            if (p.failed) break;
            continue;
        }
        if (at(&p, GT_TK_IMPL)) {
            parse_impl(&p);
            if (p.failed) break;
            continue;
        }
        if (at(&p, GT_TK_MOD) || at(&p, GT_TK_MATCH)) {
            perr_unsupported(&p, "该顶层声明");
            break;
        }
        perr(&p, cur(&p), "顶层只支持 fn/const/struct/enum/import，实际是 %s", gt_tok_name((GtTok)cur(&p)->kind));
        break;
    }
    if (errors) *errors = p.errors;
    free_struct_names(&p);
    if (p.failed) {
        gt_ast_program_free(prog);
        return NULL;
    }
    return prog;
}

/* ---------------- 释放 ---------------- */

static void free_expr(AstExpr *e);

static void free_body(AstStmt **body, uint32_t n) {
    uint32_t i;
    for (i = 0; i < n; i++) {
        AstStmt *s = body[i];
        if (!s) continue;
        switch ((AstStmtKind)s->kind) {
        case AS_LET:
        case AS_CONST:
            free(s->u.let.name);
            free(s->u.let.tyname);
            free_expr(s->u.let.init);
            break;
        case AS_ASSIGN:
            free(s->u.assign.name);
            free(s->u.assign.field);
            free_expr(s->u.assign.index);
            free_expr(s->u.assign.value);
            break;
        case AS_IF:
            free_expr(s->u.ifs.cond);
            free_body(s->u.ifs.body, s->u.ifs.nbody);
            free_body(s->u.ifs.else_body, s->u.ifs.nelse);
            break;
        case AS_WHILE:
            free_expr(s->u.whiles.cond);
            free_body(s->u.whiles.body, s->u.whiles.nbody);
            free(s->u.whiles.label);
            break;
        case AS_LOOP:
            free_expr(s->u.loops.count);
            free_body(s->u.loops.body, s->u.loops.nbody);
            break;
        case AS_FOR:
            free(s->u.fors.var);
            free_expr(s->u.fors.lo);
            free_expr(s->u.fors.hi);
            free_body(s->u.fors.body, s->u.fors.nbody);
            free_body(s->u.fors.else_body, s->u.fors.nelse);
            free(s->u.fors.label);
            break;
        case AS_DOWHILE:
            free_body(s->u.dowhile.body, s->u.dowhile.nbody);
            free_expr(s->u.dowhile.cond);
            break;
        case AS_BREAK:
        case AS_CONTINUE:
            free(s->u.jump.label);
            break;
        case AS_RETURN:
            free_expr(s->u.ret.value);
            break;
        case AS_BLOCK:
            free_body(s->u.block.body, s->u.block.nbody);
            break;
        case AS_IFLET:
            free_pat(s->u.iflet.pat);
            free_expr(s->u.iflet.subj);
            free_body(s->u.iflet.body, s->u.iflet.nbody);
            free_body(s->u.iflet.else_body, s->u.iflet.nelse);
            break;
        case AS_WHILELET:
            free_pat(s->u.whilelet.pat);
            free_expr(s->u.whilelet.subj);
            free_body(s->u.whilelet.body, s->u.whilelet.nbody);
            free(s->u.whilelet.label);
            break;
        case AS_LETTUP: {
            uint32_t k;
            for (k = 0; k < s->u.lettup.nnames; k++) free(s->u.lettup.names[k]);
            free(s->u.lettup.names);
            free_expr(s->u.lettup.init);
            break;
        }
        case AS_MULTI: {
            uint32_t k;
            for (k = 0; k < s->u.multi.nnames; k++) free(s->u.multi.names[k]);
            free(s->u.multi.names);
            for (k = 0; k < s->u.multi.nvals; k++) free_expr(s->u.multi.vals[k]);
            free(s->u.multi.vals);
            break;
        }
        case AS_DEFER:
            free_expr(s->u.deferx);
            break;
        case AS_ASM:
            free(s->u.asmtext);
            break;
        case AS_THROW:
            free_expr(s->u.throwx);
            break;
        case AS_TRY:
            free_body(s->u.tryx.body, s->u.tryx.nbody);
            free(s->u.tryx.bind);
            free_body(s->u.tryx.expt_body, s->u.tryx.nexpt);
            free_body(s->u.tryx.fily_body, s->u.tryx.nfily);
            break;
        case AS_EXPR:
            free_expr(s->u.expr);
            break;
        default:
            break;
        }
        free(s);
    }
    free(body);
}

static void free_pat(AstPattern *p) {
    uint32_t i;
    if (!p) return;
    switch ((AstPatKind)p->kind) {
    case AP_LIT:
        free_expr(p->u.lit);
        break;
    case AP_RANGE:
        free_expr(p->u.range.lo);
        free_expr(p->u.range.hi);
        break;
    case AP_OR:
        for (i = 0; i < p->u.orp.n; i++) free_pat(p->u.orp.items[i]);
        free(p->u.orp.items);
        break;
    case AP_BIND:
        free(p->u.bind.name);
        break;
    case AP_VARIANT:
        free(p->u.variant.ename);
        free(p->u.variant.vname);
        for (i = 0; i < p->u.variant.nargs; i++) free_pat(p->u.variant.args[i]);
        free(p->u.variant.args);
        break;
    default:
        break;
    }
    free(p);
}

static void free_expr(AstExpr *e) {
    if (!e) return;
    switch ((AstExprKind)e->kind) {
    case AX_STR:
        free(e->u.str);
        break;
    case AX_DECIMAL:
        free(e->u.dec);
        break;
    case AX_ASM:
        free(e->u.dec);
        break;
    case AX_IDENT:
        free(e->u.ident.name);
        break;
    case AX_UNARY:
        free_expr(e->u.un.sub);
        break;
    case AX_BINARY:
        free_expr(e->u.bin.l);
        free_expr(e->u.bin.r);
        break;
    case AX_CALL:
        free_expr(e->u.call.callee);
        {
            uint32_t i;
            for (i = 0; i < e->u.call.nargs; i++) free_expr(e->u.call.args[i]);
            free(e->u.call.args);
        }
        break;
    case AX_IF:
        {
            uint32_t i;
            for (i = 0; i < e->u.ifx.nbranch; i++) {
                free_expr(e->u.ifx.branches[i].cond);
                free_body(e->u.ifx.branches[i].body, e->u.ifx.branches[i].nbody);
            }
            free(e->u.ifx.branches);
            free_body(e->u.ifx.else_body, e->u.ifx.nelse);
        }
        break;
    case AX_FIELD:
        free_expr(e->u.field.base);
        free(e->u.field.name);
        break;
    case AX_STRUCTLIT:
        {
            uint32_t i;
            free(e->u.slit.name);
            for (i = 0; i < e->u.slit.nfields; i++) {
                free(e->u.slit.fnames[i]);
                free_expr(e->u.slit.vals[i]);
            }
            free(e->u.slit.fnames);
            free(e->u.slit.vals);
        }
        break;
    case AX_INDEX:
        free_expr(e->u.index.base);
        free_expr(e->u.index.index);
        break;
    case AX_SLICE:
        free_expr(e->u.slice.base);
        free_expr(e->u.slice.lo);
        free_expr(e->u.slice.hi);
        break;
    case AX_ENUMVAL:
        {
            uint32_t i;
            free(e->u.eval.ename);
            free(e->u.eval.vname);
            for (i = 0; i < e->u.eval.nargs; i++) free_expr(e->u.eval.args[i]);
            free(e->u.eval.args);
        }
        break;
    case AX_MATCH:
        {
            uint32_t i;
            free_expr(e->u.match.subj);
            for (i = 0; i < e->u.match.narms; i++) {
                AstArm *a = &e->u.match.arms[i];
                free_pat(a->pat);
                free_expr(a->guard);
                if (!a->shared_body) free_body(a->body, a->nbody);
            }
            free(e->u.match.arms);
        }
        break;
    case AX_TUPLE:
        {
            uint32_t i;
            for (i = 0; i < e->u.tup.n; i++) free_expr(e->u.tup.elems[i]);
            free(e->u.tup.elems);
        }
        break;
    case AX_LISTLIT:
        {
            uint32_t i;
            for (i = 0; i < e->u.list.n; i++) free_expr(e->u.list.elems[i]);
            free(e->u.list.elems);
        }
        break;
    case AX_COMPREH:
        free_expr(e->u.comp.expr);
        free(e->u.comp.var);
        free_expr(e->u.comp.iter);
        free_expr(e->u.comp.cond);
        break;
    case AX_RANGE:
        free_expr(e->u.rng.lo);
        free_expr(e->u.rng.hi);
        break;
    case AX_TRYPROP:
        free_expr(e->u.tryp.sub);
        break;
    case AX_BLOCK:
        free_body(e->u.blk.body, e->u.blk.n);
        break;
    case AX_OPTCHAIN:
        free_expr(e->u.optc.base);
        free(e->u.optc.name);
        break;
    case AX_DYNBOX:
        free(e->u.dynbox.traitname);
        free_expr(e->u.dynbox.e);
        break;
    case AX_CLOSURE:
        {
            AstFunc *f = e->u.clos;
            uint32_t k;
            if (!f) break;
            free(f->name);
            free(f->ret_tyname);
            for (k = 0; k < f->nparams; k++) {
                free(f->params[k].name);
                free(f->params[k].tyname);
            }
            free(f->params);
            free_body(f->body, f->nbody);
            for (k = 0; k < f->ncap; k++) free(f->capnames[k]);
            free(f->capnames);
            free(f->capty);
            free(f);
        }
        break;
    default:
        break;
    }
    free(e);
}

void gt_ast_program_free(AstProgram *prog) {
    uint32_t i;
    if (!prog) return;
    for (i = 0; i < prog->nfuncs; i++) {
        AstFunc *f = prog->funcs[i];
        uint32_t k;
        free(f->name);
        free(f->ret_tyname);
        for (k = 0; k < f->nparams; k++) {
            free(f->params[k].name);
            free(f->params[k].tyname);
        }
        free(f->params);
        free_body(f->body, f->nbody);
        free(f);
    }
    free(prog->funcs);
    for (i = 0; i < prog->nconsts; i++) {
        AstConst *c = prog->consts[i];
        free(c->name);
        free(c->tyname);
        free_expr(c->init);
        free(c);
    }
    free(prog->consts);
    for (i = 0; i < prog->nstructs; i++) {
        AstStruct *st = prog->structs[i];
        uint32_t k;
        free(st->name);
        for (k = 0; k < st->nfields; k++) {
            free(st->fields[k].name);
            free(st->fields[k].tyname);
        }
        free(st->fields);
        free(st);
    }
    free(prog->structs);
    for (i = 0; i < prog->nenums; i++) {
        AstEnum *en = prog->enums[i];
        uint32_t k, j;
        free(en->name);
        for (k = 0; k < en->nvariants; k++) {
            free(en->variants[k].name);
            free(en->variants[k].ptys);
            for (j = 0; j < en->variants[k].nparams; j++) free(en->variants[k].ptynames[j]);
            free(en->variants[k].ptynames);
        }
        free(en->variants);
        free(en);
    }
    free(prog->enums);
    for (i = 0; i < prog->ntraits; i++) {
        AstTrait *tr = prog->traits[i];
        uint32_t k;
        free(tr->name);
        for (k = 0; k < tr->nmethods; k++) free(tr->methods[k]);
        free(tr->methods);
        free(tr);
    }
    free(prog->traits);
    for (i = 0; i < prog->nimpls; i++) {
        AstImpl *im = prog->impls[i];
        free(im->trait_name);
        free(im->type_name);
        free(im);
    }
    free(prog->impls);
    free(prog);
}

#include "gt_ast.h"

#include "gt_diag.h"

/* GTLang 词法器（UTF-8 字节序处理：>=0x80 的字节视为标识符字符） */

typedef struct Lx {
    const char *name;
    const char *src;
    size_t len;
    size_t pos;
    uint32_t line;
    uint32_t col;
    bool at_line_start;
    GtToken *toks;
    uint32_t n;
    uint32_t cap;
    int errors;
} Lx;

typedef struct Kw {
    const char *word;
    uint8_t kind;
} Kw;

static const Kw k_keywords[] = {
    {"fn", GT_TK_FN},         {"let", GT_TK_LET},         {"mut", GT_TK_MUT},
    {"const", GT_TK_CONST},   {"if", GT_TK_IF},           {"elif", GT_TK_ELIF},
    {"else", GT_TK_ELSE},     {"while", GT_TK_WHILE},     {"for", GT_TK_FOR},
    {"in", GT_TK_IN},         {"return", GT_TK_RETURN},   {"break", GT_TK_BREAK},
    {"continue", GT_TK_CONTINUE}, {"true", GT_TK_TRUE},   {"false", GT_TK_FALSE},
    {"import", GT_TK_IMPORT}, {"as", GT_TK_AS},           {"pub", GT_TK_PUB},
    {"struct", GT_TK_STRUCT}, {"enum", GT_TK_ENUM},       {"trait", GT_TK_TRAIT},
    {"impl", GT_TK_IMPL},     {"match", GT_TK_MATCH},     {"do", GT_TK_DO},
    {"try", GT_TK_TRY},       {"expt", GT_TK_EXPT},       {"except", GT_TK_EXCEPT},
    {"fily", GT_TK_FILY},     {"finally", GT_TK_FINALLY}, {"throw", GT_TK_THROW},
    {"raise", GT_TK_RAISE},   {"extern", GT_TK_EXTERN},   {"mod", GT_TK_MOD},
    {"where", GT_TK_WHERE},   {"loop", GT_TK_LOOP},
};

const char *gt_tok_name(GtTok k) {
    switch (k) {
    case GT_TK_EOF: return "EOF";
    case GT_TK_IDENT: return "标识符";
    case GT_TK_INT: return "整数";
    case GT_TK_FLOAT: return "浮点";
    case GT_TK_DECIMAL: return "十进制";
    case GT_TK_ASMRAW: return "内联汇编";
    case GT_TK_STRING: return "字符串";
    case GT_TK_RAWSTRING: return "原始字符串";
    case GT_TK_FN: return "fn";
    case GT_TK_LET: return "let";
    case GT_TK_MUT: return "mut";
    case GT_TK_CONST: return "const";
    case GT_TK_IF: return "if";
    case GT_TK_ELIF: return "elif";
    case GT_TK_ELSE: return "else";
    case GT_TK_WHILE: return "while";
    case GT_TK_FOR: return "for";
    case GT_TK_IN: return "in";
    case GT_TK_RETURN: return "return";
    case GT_TK_BREAK: return "break";
    case GT_TK_CONTINUE: return "continue";
    case GT_TK_TRUE: return "true";
    case GT_TK_FALSE: return "false";
    case GT_TK_IMPORT: return "import";
    case GT_TK_LOOP: return "loop";
    case GT_TK_LPAREN: return "(";
    case GT_TK_RPAREN: return ")";
    case GT_TK_LBRACE: return "{";
    case GT_TK_RBRACE: return "}";
    case GT_TK_LBRACKET: return "[";
    case GT_TK_RBRACKET: return "]";
    case GT_TK_COMMA: return ",";
    case GT_TK_SEMI: return ";";
    case GT_TK_COLON: return ":";
    case GT_TK_COLONCOLON: return "::";
    case GT_TK_DOT: return ".";
    case GT_TK_DOTDOT: return "..";
    case GT_TK_ASSIGN: return "=";
    case GT_TK_COLONEQ: return ":=";
    case GT_TK_PLUS: return "+";
    case GT_TK_MINUS: return "-";
    case GT_TK_STAR: return "*";
    case GT_TK_SLASH: return "/";
    case GT_TK_SLASHSLASH: return "//";
    case GT_TK_PERCENT: return "%";
    case GT_TK_EQ: return "==";
    case GT_TK_NE: return "!=";
    case GT_TK_LT: return "<";
    case GT_TK_LE: return "<=";
    case GT_TK_GT: return ">";
    case GT_TK_GE: return ">=";
    case GT_TK_SHL: return "<<";
    case GT_TK_SHR: return ">>";
    case GT_TK_AMP: return "&";
    case GT_TK_PIPE: return "|";
    case GT_TK_CARET: return "^";
    case GT_TK_TILDE: return "~";
    case GT_TK_BANG: return "!";
    case GT_TK_ANDAND: return "&&";
    case GT_TK_OROR: return "||";
    case GT_TK_PLUSEQ: return "+=";
    case GT_TK_MINUSEQ: return "-=";
    case GT_TK_STAREQ: return "*=";
    case GT_TK_SLASHEQ: return "/=";
    case GT_TK_PERCENTEQ: return "%=";
    case GT_TK_AMPEQ: return "&=";
    case GT_TK_PIPEEQ: return "|=";
    case GT_TK_PIPE2: return "|>";
    case GT_TK_CARETEQ: return "^=";
    case GT_TK_SHLEQ: return "<<=";
    case GT_TK_SHREQ: return ">>=";
    case GT_TK_PLUSPLUS: return "++";
    case GT_TK_MINUSMINUS: return "--";
    case GT_TK_ARROW: return "->";
    case GT_TK_FATARROW: return "=>";
    case GT_TK_AT: return "@";
    case GT_TK_QUESTION: return "?";
    case GT_TK_QUESTIONDOT: return "?.";
    case GT_TK_QUESTIONQUESTION: return "??";
    default: return "?";
    }
}

static void lx_error(Lx *lx, uint32_t line, uint32_t col, const char *msg) {
    gt_diag(GT_DIAG_ERROR, "%s:%u:%u: E001: %s", lx->name, line, col, msg);
    lx->errors++;
}

static void push_tok(Lx *lx, uint8_t kind, uint32_t line, uint32_t col, char *text, int64_t ival) {
    GtToken *t;
    if (lx->n == lx->cap) {
        lx->cap = lx->cap ? lx->cap * 2 : 64;
        lx->toks = (GtToken *)gt_xrealloc(lx->toks, lx->cap * sizeof(GtToken));
    }
    t = &lx->toks[lx->n++];
    memset(t, 0, sizeof(*t));
    t->kind = kind;
    t->starts_line = lx->at_line_start ? 1 : 0;
    t->line = (uint16_t)line;
    t->col = (uint16_t)col;
    t->text = text;
    t->ival = ival;
    lx->at_line_start = false;
}

static bool is_ident_start(unsigned char c) {
    return c == '_' || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c >= 0x80;
}

static bool is_ident_cont(unsigned char c) {
    return is_ident_start(c) || (c >= '0' && c <= '9');
}

static int hex_val(int c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/* 解码字符串：成功返回堆字符串，失败返回 NULL（已报错） */
static char *lex_string(Lx *lx, char quote) {
    uint32_t line = lx->line, col = lx->col;
    GtBuf *b = gt_buf_new();
    char *out;
    lx->pos++;
    lx->col++;
    while (lx->pos < lx->len) {
        unsigned char c = (unsigned char)lx->src[lx->pos];
        if (c == (unsigned char)quote) {
            lx->pos++;
            lx->col++;
            out = (char *)gt_xmalloc(b->len + 1);
            if (b->len) memcpy(out, b->data, b->len);
            out[b->len] = '\0';
            gt_buf_free(b);
            return out;
        }
        if (c == '\n') break;
        if (c == '\\') {
            lx->pos++;
            lx->col++;
            if (lx->pos >= lx->len) break;
            c = (unsigned char)lx->src[lx->pos];
            switch (c) {
            case 'n': gt_buf_u8(b, '\n'); break;
            case 't': gt_buf_u8(b, '\t'); break;
            case 'r': gt_buf_u8(b, '\r'); break;
            case '0': gt_buf_u8(b, '\0'); break;
            case '\\': gt_buf_u8(b, '\\'); break;
            case '"': gt_buf_u8(b, '"'); break;
            case '\'': gt_buf_u8(b, '\''); break;
            case '$': gt_buf_u8(b, 0x01); break; /* 字面 $（避免插值） */
            case 'x': {
                int h1, h2;
                if (lx->pos + 2 < lx->len && (h1 = hex_val((unsigned char)lx->src[lx->pos + 1])) >= 0 &&
                    (h2 = hex_val((unsigned char)lx->src[lx->pos + 2])) >= 0) {
                    gt_buf_u8(b, (uint8_t)(h1 * 16 + h2));
                    lx->pos += 2;
                    lx->col += 2;
                } else {
                    lx_error(lx, line, col, "非法的 \\x 转义");
                }
                break;
            }
            default:
                lx_error(lx, line, col, "非法的转义字符");
                gt_buf_u8(b, c);
                break;
            }
            lx->pos++;
            lx->col++;
            continue;
        }
        if (c == '$' && lx->pos + 1 < lx->len && lx->src[lx->pos + 1] == '{') {
            int depth = 1;
            gt_buf_u8(b, '$');
            gt_buf_u8(b, '{');
            lx->pos += 2;
            lx->col += 2;
            while (lx->pos < lx->len && depth > 0) {
                char d = lx->src[lx->pos];
                if (d == '\n') break;
                if (d == '"') {
                    gt_buf_u8(b, (uint8_t)d);
                    lx->pos++;
                    lx->col++;
                    while (lx->pos < lx->len) {
                        char q = lx->src[lx->pos];
                        if (q == '\\' && lx->pos + 1 < lx->len) {
                            gt_buf_u8(b, (uint8_t)q);
                            gt_buf_u8(b, (uint8_t)lx->src[lx->pos + 1]);
                            lx->pos += 2;
                            lx->col += 2;
                            continue;
                        }
                        gt_buf_u8(b, (uint8_t)q);
                        lx->pos++;
                        lx->col++;
                        if (q == '"') break;
                    }
                    continue;
                }
                if (d == '{') depth++;
                else if (d == '}') depth--;
                gt_buf_u8(b, (uint8_t)d);
                lx->pos++;
                lx->col++;
            }
            if (depth != 0) lx_error(lx, line, col, "字符串插值 ${...} 未闭合");
            continue;
        }
        gt_buf_u8(b, c);
        lx->pos++;
        lx->col++;
    }
    lx_error(lx, line, col, "未闭合的字符串字面量");
    gt_buf_free(b);
    return NULL;
}

static void lex_number(Lx *lx) {
    uint32_t line = lx->line, col = lx->col;
    size_t start = lx->pos;
    const char *s = lx->src;
    int base = 10;
    int64_t v = 0;
    bool overflow = false;
    bool is_float = false;
    size_t digits = 0;

    if (s[lx->pos] == '0' && lx->pos + 1 < lx->len) {
        char c = s[lx->pos + 1];
        if (c == 'x' || c == 'X') {
            base = 16;
            lx->pos += 2;
            lx->col += 2;
        } else if (c == 'b' || c == 'B') {
            base = 2;
            lx->pos += 2;
            lx->col += 2;
        } else if (c == 'o' || c == 'O') {
            base = 8;
            lx->pos += 2;
            lx->col += 2;
        }
    }
    while (lx->pos < lx->len) {
        char c = s[lx->pos];
        int d;
        if (c == '_') {
            lx->pos++;
            lx->col++;
            continue;
        }
        d = hex_val((unsigned char)c);
        if (d < 0 || d >= base) break;
        if (v > (INT64_MAX - d) / base) overflow = true;
        v = v * base + d;
        digits++;
        lx->pos++;
        lx->col++;
    }
    if (base == 10) {
        /* 浮点：小数点后必须跟数字 */
        if (lx->pos + 1 < lx->len && s[lx->pos] == '.' && s[lx->pos + 1] >= '0' && s[lx->pos + 1] <= '9') {
            is_float = true;
            lx->pos++;
            lx->col++;
            while (lx->pos < lx->len && ((s[lx->pos] >= '0' && s[lx->pos] <= '9') || s[lx->pos] == '_')) {
                lx->pos++;
                lx->col++;
            }
        }
        if (lx->pos < lx->len && (s[lx->pos] == 'e' || s[lx->pos] == 'E')) {
            size_t save = lx->pos;
            lx->pos++;
            lx->col++;
            if (lx->pos < lx->len && (s[lx->pos] == '+' || s[lx->pos] == '-')) {
                lx->pos++;
                lx->col++;
            }
            if (lx->pos < lx->len && s[lx->pos] >= '0' && s[lx->pos] <= '9') {
                is_float = true;
                while (lx->pos < lx->len && s[lx->pos] >= '0' && s[lx->pos] <= '9') {
                    lx->pos++;
                    lx->col++;
                }
            } else {
                lx->pos = save; /* 不是指数：回退 */
            }
        }
    }
    /* 十进制字面量：数字后紧跟 d，且 d 后不是标识符字符 */
    if (base == 10 && lx->pos < lx->len && s[lx->pos] == 'd' &&
        (lx->pos + 1 >= lx->len || !is_ident_cont((unsigned char)s[lx->pos + 1]))) {
        size_t n = lx->pos - start;
        char *buf;
        size_t i, k = 0;
        lx->pos++;
        lx->col++;
        buf = (char *)gt_xmalloc(n + 1);
        for (i = 0; i < n; i++) {
            if (s[start + i] != '_') buf[k++] = s[start + i];
        }
        buf[k] = '\0';
        push_tok(lx, GT_TK_DECIMAL, line, col, buf, 0);
        return;
    }
    if (digits == 0) lx_error(lx, line, col, "非法的数字字面量");
    if (overflow) lx_error(lx, line, col, "整数字面量溢出 i64 范围");
    if (is_float) {
        size_t n = lx->pos - start;
        char *buf = (char *)gt_xmalloc(n + 1);
        size_t i, k = 0;
        for (i = 0; i < n; i++) {
            if (s[start + i] != '_') buf[k++] = s[start + i];
        }
        buf[k] = '\0';
        push_tok(lx, GT_TK_FLOAT, line, col, NULL, 0);
        lx->toks[lx->n - 1].fval = strtod(buf, NULL);
        free(buf);
        return;
    }    push_tok(lx, GT_TK_INT, line, col, NULL, v);
}

/* asm { ... }：整块捕获为原始文本 token（内容交给内嵌 NASM 子集汇编器） */
static int asm_block_ahead(Lx *lx) {
    size_t p = lx->pos;
    if (p + 3 > lx->len) return 0;
    if (!(lx->src[p] == 'a' && lx->src[p + 1] == 's' && lx->src[p + 2] == 'm')) return 0;
    p += 3;
    while (p < lx->len && (lx->src[p] == ' ' || lx->src[p] == '\t' || lx->src[p] == '\r' || lx->src[p] == '\n')) p++;
    return p < lx->len && lx->src[p] == '{';
}

static void lex_asm_block(Lx *lx) {
    uint32_t line = lx->line, col = lx->col;
    size_t start;
    int depth = 1;
    char *raw;
    size_t n;
    lx->pos += 3;
    lx->col += 3;
    while (lx->pos < lx->len && lx->src[lx->pos] != '{') {
        if (lx->src[lx->pos] == '\n') {
            lx->line++;
            lx->col = 1;
        } else {
            lx->col++;
        }
        lx->pos++;
    }
    if (lx->pos < lx->len) {
        lx->pos++;
        lx->col++;
    }
    start = lx->pos;
    while (lx->pos < lx->len && depth > 0) {
        char c = lx->src[lx->pos];
        if (c == '{') depth++;
        else if (c == '}') {
            depth--;
            if (depth == 0) break;
        }
        if (c == '\n') {
            lx->line++;
            lx->col = 1;
        } else {
            lx->col++;
        }
        lx->pos++;
    }
    n = lx->pos - start;
    raw = (char *)gt_xmalloc(n + 1);
    memcpy(raw, lx->src + start, n);
    raw[n] = '\0';
    if (lx->pos < lx->len) {
        lx->pos++;
        lx->col++;
    }
    push_tok(lx, GT_TK_ASMRAW, line, col, raw, 0);
}

static void lex_ident(Lx *lx) {
    uint32_t line = lx->line, col = lx->col;
    size_t start = lx->pos;
    size_t n, i;
    char *name;
    while (lx->pos < lx->len && is_ident_cont((unsigned char)lx->src[lx->pos])) {
        lx->pos++;
        lx->col++;
    }
    n = lx->pos - start;
    name = (char *)gt_xmalloc(n + 1);
    memcpy(name, lx->src + start, n);
    name[n] = '\0';
    for (i = 0; i < GT_ARRAY_LEN(k_keywords); i++) {
        if (strcmp(name, k_keywords[i].word) == 0) {
            free(name);
            push_tok(lx, k_keywords[i].kind, line, col, NULL, 0);
            return;
        }
    }
    push_tok(lx, GT_TK_IDENT, line, col, name, 0);
}

static void skip_comment(Lx *lx) {
    while (lx->pos < lx->len && lx->src[lx->pos] != '\n') {
        lx->pos++;
        lx->col++;
    }
}

static void next_char(Lx *lx) {
    if (lx->pos < lx->len && lx->src[lx->pos] == '\n') {
        lx->line++;
        lx->col = 1;
        lx->at_line_start = true;
    } else {
        lx->col++;
    }
    lx->pos++;
}

bool gt_lex_all(const char *name, const char *src, GtTokens *out, int *errors) {
    Lx lx;
    memset(&lx, 0, sizeof(lx));
    lx.name = name ? name : "<source>";
    lx.src = src ? src : "";
    lx.len = strlen(lx.src);
    lx.line = 1;
    lx.col = 1;
    lx.at_line_start = true;
    out->items = NULL;
    out->count = 0;
    if (errors) *errors = 0;

    /* 剥离 UTF-8 BOM */
    if (lx.len >= 3 && (unsigned char)lx.src[0] == 0xEF && (unsigned char)lx.src[1] == 0xBB &&
        (unsigned char)lx.src[2] == 0xBF) {
        lx.pos = 3;
    }

    while (lx.pos < lx.len) {
        unsigned char c = (unsigned char)lx.src[lx.pos];
        uint32_t line = lx.line, col = lx.col;
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
            next_char(&lx);
            continue;
        }
        if (c == '#') {
            skip_comment(&lx);
            continue;
        }
        if (c == '/' && lx.pos + 1 < lx.len && lx.src[lx.pos + 1] == '*') {
            lx_error(&lx, line, col, "不支持块注释 /* ... */");
            skip_comment(&lx);
            continue;
        }
        if (c == '/' && lx.pos + 1 < lx.len && lx.src[lx.pos + 1] == '/' && lx.at_line_start) {
            skip_comment(&lx);
            continue;
        }
        if (c >= '0' && c <= '9') {
            lex_number(&lx);
            continue;
        }
        if (c == 'r' && lx.pos + 1 < lx.len && lx.src[lx.pos + 1] == '"') {
            /* 原始字符串 r"..."：不解转义、不做插值 */
            size_t start, n;
            char *raw;
            uint32_t tl = lx.line, tc = lx.col;
            lx.pos += 2;
            lx.col += 2;
            start = lx.pos;
            while (lx.pos < lx.len && lx.src[lx.pos] != '"' && lx.src[lx.pos] != '\n') {
                lx.pos++;
                lx.col++;
            }
            n = lx.pos - start;
            raw = (char *)gt_xmalloc(n + 1);
            memcpy(raw, lx.src + start, n);
            raw[n] = '\0';
            if (lx.pos < lx.len && lx.src[lx.pos] == '"') {
                lx.pos++;
                lx.col++;
            } else {
                lx_error(&lx, tl, tc, "原始字符串未闭合");
            }
            push_tok(&lx, GT_TK_RAWSTRING, tl, tc, raw, 0);
            continue;
        }
        if (c == 'a' && asm_block_ahead(&lx)) {
            lex_asm_block(&lx);
            continue;
        }
        if (is_ident_start(c)) {
            lex_ident(&lx);
            continue;
        }
        if (c == '"' || c == '\'') {
            char *s = lex_string(&lx, (char)c);
            if (s) {
                if (c == '\'') {
                    /* 字符字面量：单字节，按整数处理 */
                    if (s[0] && !s[1]) push_tok(&lx, GT_TK_INT, line, col, NULL, (int64_t)(unsigned char)s[0]);
                    else lx_error(&lx, line, col, "字符字面量必须是单个字节");
                    free(s);
                } else {
                    push_tok(&lx, GT_TK_STRING, line, col, s, 0);
                }
            }
            continue;
        }
        /* 运算符（最长匹配） */
        {
            static const struct {
                const char *s;
                uint8_t k;
            } ops[] = {
                {"<<=", GT_TK_SHLEQ}, {">>=", GT_TK_SHREQ},
                {"==", GT_TK_EQ},     {"!=", GT_TK_NE},     {"<=", GT_TK_LE},   {">=", GT_TK_GE},
                {"<<", GT_TK_SHL},    {">>", GT_TK_SHR},    {"&&", GT_TK_ANDAND}, {"||", GT_TK_OROR},
                {"+=", GT_TK_PLUSEQ}, {"-=", GT_TK_MINUSEQ}, {"*=", GT_TK_STAREQ}, {"/=", GT_TK_SLASHEQ},
                {"%=", GT_TK_PERCENTEQ}, {"&=", GT_TK_AMPEQ}, {"|=", GT_TK_PIPEEQ}, {"^=", GT_TK_CARETEQ},
                {"++", GT_TK_PLUSPLUS}, {"--", GT_TK_MINUSMINUS}, {"->", GT_TK_ARROW}, {"=>", GT_TK_FATARROW},
                {"::", GT_TK_COLONCOLON}, {":=", GT_TK_COLONEQ}, {"..", GT_TK_DOTDOT}, {"?.", GT_TK_QUESTIONDOT},
                {"??", GT_TK_QUESTIONQUESTION}, {"//", GT_TK_SLASHSLASH}, {"|>", GT_TK_PIPE2},
            };
            size_t k, oi;
            bool matched = false;
            for (k = 0; k < GT_ARRAY_LEN(ops); k++) {
                size_t n = strlen(ops[k].s);
                if (lx.pos + n <= lx.len && memcmp(lx.src + lx.pos, ops[k].s, n) == 0) {
                    for (oi = 0; oi < n; oi++) next_char(&lx);
                    push_tok(&lx, ops[k].k, line, col, NULL, 0);
                    matched = true;
                    break;
                }
            }
            if (matched) continue;
        }
        {
            uint8_t k = GT_TK_COUNT;
            switch (c) {
            case '(': k = GT_TK_LPAREN; break;
            case ')': k = GT_TK_RPAREN; break;
            case '{': k = GT_TK_LBRACE; break;
            case '}': k = GT_TK_RBRACE; break;
            case '[': k = GT_TK_LBRACKET; break;
            case ']': k = GT_TK_RBRACKET; break;
            case ',': k = GT_TK_COMMA; break;
            case ';': k = GT_TK_SEMI; break;
            case ':': k = GT_TK_COLON; break;
            case '.': k = GT_TK_DOT; break;
            case '=': k = GT_TK_ASSIGN; break;
            case '+': k = GT_TK_PLUS; break;
            case '-': k = GT_TK_MINUS; break;
            case '*': k = GT_TK_STAR; break;
            case '/': k = GT_TK_SLASH; break;
            case '%': k = GT_TK_PERCENT; break;
            case '<': k = GT_TK_LT; break;
            case '>': k = GT_TK_GT; break;
            case '&': k = GT_TK_AMP; break;
            case '|': k = GT_TK_PIPE; break;
            case '^': k = GT_TK_CARET; break;
            case '~': k = GT_TK_TILDE; break;
            case '!': k = GT_TK_BANG; break;
            case '@': k = GT_TK_AT; break;
            case '?': k = GT_TK_QUESTION; break;
            default: break;
            }
            if (k == GT_TK_COUNT) {
                char msg[64];
                snprintf(msg, sizeof(msg), "无法识别的字符（0x%02x）", (unsigned)c);
                lx_error(&lx, line, col, msg);
                next_char(&lx);
                continue;
            }
            next_char(&lx);
            push_tok(&lx, k, line, col, NULL, 0);
        }
    }
    push_tok(&lx, GT_TK_EOF, lx.line, lx.col, NULL, 0);
    out->items = lx.toks;
    out->count = lx.n;
    if (errors) *errors = lx.errors;
    return lx.errors == 0;
}

void gt_tokens_free(GtTokens *t) {
    uint32_t i;
    if (!t || !t->items) return;
    for (i = 0; i < t->count; i++) free(t->items[i].text);
    free(t->items);
    t->items = NULL;
    t->count = 0;
}

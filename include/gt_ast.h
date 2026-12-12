#ifndef GT_AST_H
#define GT_AST_H

#include "gt_common.h"

/* ---------------- 词法 ---------------- */

typedef enum GtTok {
    GT_TK_EOF = 0,
    GT_TK_IDENT,
    GT_TK_INT,
    GT_TK_FLOAT,
    GT_TK_STRING,
    GT_TK_RAWSTRING,
    /* 关键字 */
    GT_TK_FN,
    GT_TK_LET,
    GT_TK_MUT,
    GT_TK_CONST,
    GT_TK_IF,
    GT_TK_ELIF,
    GT_TK_ELSE,
    GT_TK_WHILE,
    GT_TK_FOR,
    GT_TK_IN,
    GT_TK_RETURN,
    GT_TK_BREAK,
    GT_TK_CONTINUE,
    GT_TK_TRUE,
    GT_TK_FALSE,
    GT_TK_IMPORT,
    GT_TK_AS,
    GT_TK_PUB,
    GT_TK_STRUCT,
    GT_TK_ENUM,
    GT_TK_TRAIT,
    GT_TK_IMPL,
    GT_TK_MATCH,
    GT_TK_DO,
    GT_TK_TRY,
    GT_TK_EXPT,
    GT_TK_EXCEPT,
    GT_TK_FILY,
    GT_TK_FINALLY,
    GT_TK_THROW,
    GT_TK_RAISE,
    GT_TK_EXTERN,
    GT_TK_MOD,
    GT_TK_WHERE,
    GT_TK_LOOP,
    /* 标点与运算符 */
    GT_TK_LPAREN,
    GT_TK_RPAREN,
    GT_TK_LBRACE,
    GT_TK_RBRACE,
    GT_TK_LBRACKET,
    GT_TK_RBRACKET,
    GT_TK_COMMA,
    GT_TK_SEMI,
    GT_TK_COLON,
    GT_TK_COLONCOLON,
    GT_TK_DOT,
    GT_TK_DOTDOT,
    GT_TK_ASSIGN,
    GT_TK_COLONEQ,
    GT_TK_PLUS,
    GT_TK_MINUS,
    GT_TK_STAR,
    GT_TK_SLASH,
    GT_TK_SLASHSLASH,
    GT_TK_PERCENT,
    GT_TK_EQ,
    GT_TK_NE,
    GT_TK_LT,
    GT_TK_LE,
    GT_TK_GT,
    GT_TK_GE,
    GT_TK_SHL,
    GT_TK_SHR,
    GT_TK_AMP,
    GT_TK_PIPE,
    GT_TK_CARET,
    GT_TK_TILDE,
    GT_TK_BANG,
    GT_TK_ANDAND,
    GT_TK_OROR,
    GT_TK_PLUSEQ,
    GT_TK_MINUSEQ,
    GT_TK_STAREQ,
    GT_TK_SLASHEQ,
    GT_TK_PERCENTEQ,
    GT_TK_AMPEQ,
    GT_TK_PIPEEQ,
    GT_TK_CARETEQ,
    GT_TK_SHLEQ,
    GT_TK_SHREQ,
    GT_TK_PLUSPLUS,
    GT_TK_MINUSMINUS,
    GT_TK_ARROW,
    GT_TK_FATARROW,
    GT_TK_AT,
    GT_TK_QUESTION,
    GT_TK_QUESTIONDOT,
    GT_TK_QUESTIONQUESTION,
    GT_TK_PIPE2, /* |> 管道 */
    GT_TK_DECIMAL,
    GT_TK_ASMRAW, /* asm { ... } 整块原始文本 */
    GT_TK_COUNT
} GtTok;

typedef struct GtToken {
    uint8_t kind;
    uint8_t starts_line; /* 该 token 是其所在行的第一个 token */
    uint16_t line;
    uint16_t col;
    int64_t ival; /* TK_INT */
    double fval;  /* TK_FLOAT */
    char *text;   /* TK_IDENT / TK_STRING（解码后） */
} GtToken;

typedef struct GtTokens {
    GtToken *items;
    uint32_t count;
} GtTokens;

/* 词法分析：成功返回 true；错误已通过 gt_diag 输出（E001） */
bool gt_lex_all(const char *name, const char *src, GtTokens *out, int *errors);
void gt_tokens_free(GtTokens *t);
const char *gt_tok_name(GtTok k); /* 供诊断显示 */

/* ---------------- 类型 ---------------- */

typedef enum AstType {
    ATY_UNKNOWN = 0,
    ATY_I64,
    ATY_BOOL,
    ATY_STR,
    ATY_F64,
    ATY_F32,
    ATY_VOID,
    ATY_OTHER,
    ATY_DEC
} AstType;

/* 聚合类型编码：解析期以类型名保存，降级期解析为表序号编码。
 * 单字节空间划分：0..63 内建/未知，64..95 结构体，96..159 枚举，160..255 元组。 */
#define ATY_STRUCT_BASE 64
#define ATY_ENUM_BASE 96
#define ATY_TUPLE_BASE 160
#define ATY_IS_STRUCT(t) ((uint8_t)(t) >= ATY_STRUCT_BASE && (uint8_t)(t) < ATY_ENUM_BASE)
#define ATY_IS_ENUM(t) ((uint8_t)(t) >= ATY_ENUM_BASE && (uint8_t)(t) < ATY_TUPLE_BASE)
#define ATY_IS_TUPLE(t) ((uint8_t)(t) >= ATY_TUPLE_BASE)
#define ATY_IS_AGG(t) (ATY_IS_STRUCT(t) || ATY_IS_ENUM(t) || ATY_IS_TUPLE(t))

/* ---------------- 表达式 ---------------- */

typedef enum AstExprKind {
    AX_INT = 0,
    AX_BOOL,
    AX_IDENT,
    AX_UNARY,
    AX_BINARY,
    AX_CALL,
    AX_IF,
    AX_STR,
    AX_FIELD,
    AX_STRUCTLIT,
    AX_ENUMVAL,
    AX_MATCH,
    AX_FLOAT,
    AX_INDEX,
    AX_SLICE,
    AX_TUPLE,
    AX_LISTLIT,
    AX_COMPREH,
    AX_RANGE,
    AX_TRYPROP,
    AX_CLOSURE,
    AX_BLOCK,
    AX_OPTCHAIN,
    AX_DYNBOX,
    AX_DECIMAL,
    AX_ASM,
    AX_ERROR
} AstExprKind;

typedef enum AstBinOp {
    AB_ADD = 0,
    AB_SUB,
    AB_MUL,
    AB_DIV,
    AB_IDIV,
    AB_MOD,
    AB_SHL,
    AB_SHR,
    AB_BAND,
    AB_BOR,
    AB_BXOR,
    AB_EQ,
    AB_NE,
    AB_LT,
    AB_LE,
    AB_GT,
    AB_GE,
    AB_LAND,
    AB_LOR,
    AB_COALESCE,
    AB_IN
} AstBinOp;

typedef enum AstUnOp { AU_NEG = 0, AU_NOT, AU_BNOT } AstUnOp;

struct AstStmt;

typedef struct AstBranch {
    struct AstExpr *cond;
    struct AstStmt **body;
    uint32_t nbody;
} AstBranch;

/* ---------------- 模式（match / if let / while let） ---------------- */

typedef enum AstPatKind {
    AP_WILD = 0,
    AP_LIT,
    AP_RANGE,
    AP_OR,
    AP_BIND,
    AP_VARIANT,
    AP_ERROR
} AstPatKind;

typedef struct AstPattern {
    uint8_t kind;
    uint16_t line;
    uint16_t col;
    union {
        struct AstExpr *lit;
        struct {
            struct AstExpr *lo, *hi;
        } range;
        struct {
            struct AstPattern **items;
            uint32_t n;
        } orp;
        struct {
            char *name;
        } bind;
        struct {
            char *ename;
            char *vname;
            struct AstPattern **args;
            uint32_t nargs;
        } variant;
    } u;
} AstPattern;

typedef struct AstArm {
    AstPattern *pat;
    struct AstExpr *guard;
    struct AstStmt **body;
    uint32_t nbody;
    uint8_t shared_body; /* OR 拆分产生的分支共享同一份分支体 */
} AstArm;

typedef struct AstExpr {
    uint8_t kind;
    uint16_t line;
    uint16_t col;
    union {
        int64_t ival;
        double fval; /* AX_FLOAT */
        char *str;   /* AX_STR：已解码的字节串 */
        struct {
            char *name;
        } ident;
        struct {
            uint8_t op; /* AstUnOp */
            struct AstExpr *sub;
        } un;
        struct {
            uint8_t op; /* AstBinOp */
            struct AstExpr *l, *r;
        } bin;
        struct {
            struct AstExpr *callee;
            struct AstExpr **args;
            uint32_t nargs;
        } call;
        struct {
            uint32_t nbranch;
            AstBranch *branches;
            struct AstStmt **else_body;
            uint32_t nelse;
            uint8_t has_else;
        } ifx;
        struct {
            struct AstExpr *base;
            char *name;
        } field;
        struct {
            char *name;
            char **fnames;
            struct AstExpr **vals;
            uint32_t nfields;
        } slit;
        struct {
            char *ename;
            char *vname;
            struct AstExpr **args;
            uint32_t nargs;
        } eval;
        struct {
            struct AstExpr *subj;
            AstArm *arms;
            uint32_t narms;
        } match;
        struct {
            struct AstExpr *base;
            struct AstExpr *index;
        } index;
        struct {
            struct AstExpr *base;
            struct AstExpr *lo;
            struct AstExpr *hi;
        } slice;
        struct {
            struct AstExpr **elems;
            uint32_t n;
        } tup;
        struct {
            struct AstExpr **elems;
            uint32_t n;
        } list;
        struct {
            struct AstExpr *expr;
            char *var;
            struct AstExpr *iter;
            struct AstExpr *cond;
        } comp;
        struct {
            struct AstExpr *lo, *hi;
        } rng;
        struct {
            struct AstExpr *sub;
        } tryp;
        struct AstFunc *clos;
        struct {
            struct AstStmt **body;
            uint32_t n;
        } blk;
        struct {
            struct AstExpr *base;
            char *name;
        } optc;
        struct {
            char *traitname;
            struct AstExpr *e;
        } dynbox;
        char *dec; /* AX_DECIMAL：十进制字面量文本 */
    } u;
} AstExpr;

/* ---------------- 语句 ---------------- */

typedef enum AstStmtKind {
    AS_LET = 0,
    AS_CONST,
    AS_ASSIGN,
    AS_IF,
    AS_WHILE,
    AS_LOOP,
    AS_FOR,
    AS_BREAK,
    AS_CONTINUE,
    AS_RETURN,
    AS_BLOCK,
    AS_EXPR,
    AS_IFLET,
    AS_WHILELET,
    AS_DOWHILE,
    AS_LETTUP,
    AS_MULTI,
    AS_DEFER,
    AS_TRY,
    AS_THROW,
    AS_ASM
} AstStmtKind;

typedef struct AstStmt {
    uint8_t kind;
    uint16_t line;
    uint16_t col;
    union {
        struct {
            char *name;
            uint8_t mut;
            uint8_t is_const;
            uint8_t ty; /* AstType */
            uint8_t has_ty;
            char *tyname; /* 非内建类型名（结构体），无则为 NULL */
            struct AstExpr *init;
        } let;
        struct {
            char *name;
            char *field; /* 非 NULL 表示 name.field 赋值 */
            uint8_t op;  /* GT_TK_ASSIGN 或复合赋值 token */
            uint8_t inc; /* 0 / +1 / -1 */
            struct AstExpr *index; /* 非 NULL 表示 name[index] 赋值 */
            struct AstExpr *value;
        } assign;
        struct {
            struct AstExpr *cond;
            struct AstStmt **body;
            uint32_t nbody;
            struct AstStmt **else_body;
            uint32_t nelse;
            uint8_t has_else;
        } ifs;
        struct {
            struct AstExpr *cond;
            struct AstStmt **body;
            uint32_t nbody;
            char *label;
        } whiles;
        struct {
            struct AstExpr *count;
            struct AstStmt **body;
            uint32_t nbody;
        } loops;
        struct {
            char *var;
            struct AstExpr *lo, *hi;
            struct AstStmt **body;
            uint32_t nbody;
            char *label;
            struct AstStmt **else_body;
            uint32_t nelse;
        } fors;
        struct {
            struct AstStmt **body;
            uint32_t nbody;
            struct AstExpr *cond;
        } dowhile;
        struct {
            char *label;
        } jump;
        struct {
            struct AstExpr *value;
            uint8_t has;
        } ret;
        struct {
            struct AstStmt **body;
            uint32_t nbody;
        } block;
        struct {
            AstPattern *pat;
            struct AstExpr *subj;
            struct AstStmt **body;
            uint32_t nbody;
            struct AstStmt **else_body;
            uint32_t nelse;
            uint8_t has_else;
        } iflet;
        struct {
            AstPattern *pat;
            struct AstExpr *subj;
            struct AstStmt **body;
            uint32_t nbody;
            char *label;
        } whilelet;
        struct {
            char **names;
            uint32_t nnames;
            uint8_t mut;
            struct AstExpr *init;
        } lettup;
        struct {
            char **names;
            uint32_t nnames;
            struct AstExpr **vals;
            uint32_t nvals;
        } multi;
        struct AstExpr *deferx;
        struct {
            struct AstStmt **body;
            uint32_t nbody;
            char *bind; /* expt 绑定名，可为 NULL */
            struct AstStmt **expt_body;
            uint32_t nexpt;
            uint8_t has_expt;
            struct AstStmt **fily_body;
            uint32_t nfily;
            uint8_t has_fily;
        } tryx;
        struct AstExpr *throwx;
        struct AstExpr *expr;
        char *asmtext; /* AS_ASM：asm { ... } 原始文本 */
    } u;
} AstStmt;

/* ---------------- 顶层 ---------------- */

typedef struct AstParam {
    char *name;
    uint8_t ty;
    uint8_t has_ty;
    char *tyname;
    uint16_t line;
} AstParam;

typedef struct AstFunc {
    char *name;
    AstParam *params;
    uint32_t nparams;
    uint8_t ret_ty;
    uint8_t has_ret;
    char *ret_tyname;
    AstStmt **body;
    uint32_t nbody;
    uint16_t line;
    uint8_t is_closure;
    char **capnames; /* 闭包捕获的变量名（按值快照） */
    uint8_t *capty;
    uint32_t ncap;
} AstFunc;

typedef struct AstConst {
    char *name;
    uint8_t ty;
    uint8_t has_ty;
    char *tyname;
    AstExpr *init;
    uint16_t line;
} AstConst;

typedef struct AstStructField {
    char *name;
    uint8_t ty;
    char *tyname;
    uint16_t line;
} AstStructField;

typedef struct AstStruct {
    char *name;
    AstStructField *fields;
    uint32_t nfields;
    uint16_t line;
} AstStruct;

typedef struct AstVariant {
    char *name;
    uint8_t *ptys;
    char **ptynames;
    uint32_t nparams;
    uint16_t line;
} AstVariant;

typedef struct AstEnum {
    char *name;
    AstVariant *variants;
    uint32_t nvariants;
    uint16_t line;
} AstEnum;

typedef struct AstTrait {
    char *name;
    char **methods;
    uint32_t nmethods;
    uint16_t line;
} AstTrait;

typedef struct AstImpl {
    char *trait_name; /* 固有 impl 为 NULL */
    char *type_name;
    uint16_t line;
} AstImpl;

typedef struct AstProgram {
    AstFunc **funcs;
    uint32_t nfuncs;
    AstConst **consts;
    uint32_t nconsts;
    AstStruct **structs;
    uint32_t nstructs;
    AstEnum **enums;
    uint32_t nenums;
    AstTrait **traits;
    uint32_t ntraits;
    AstImpl **impls;
    uint32_t nimpls;
} AstProgram;

AstProgram *gt_parse_program(const char *name, const GtTokens *toks, int *errors);
void gt_ast_program_free(AstProgram *p);

#endif /* GT_AST_H */

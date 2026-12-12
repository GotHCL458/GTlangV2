#include "gt_front.h"

#include <ctype.h>

#include "gt_abi.h"
#include "gt_cgen.h"
#include "gt_codegen.h"
#include "gt_diag.h"
#include "gt_ir.h"
#include "gt_obj.h"
#include "gt_platform.h"
#include "gt_tcc.h"

static void free_funcs(GtFunc **funcs, uint32_t n) {
    uint32_t i;
    if (!funcs) return;
    for (i = 0; i < n; i++) gt_func_free(funcs[i]);
    free(funcs);
}

static bool has_main(GtFunc **funcs, uint32_t n) {
    uint32_t i;
    for (i = 0; i < n; i++) {
        if (strcmp(funcs[i]->name, "main") == 0) return true;
    }
    return false;
}

/* 把字符串字面量写进 .rdata 并登记符号（LIR 里的 GT_OP_ADDR 已引用同名符号） */
static void add_string_literals(GtObject *obj) {
    uint32_t i, n = gt_front_string_count();
    int sec = -1;
    if (!n) return;
    for (i = 0; i < obj->nsections; i++) {
        if (strcmp(obj->sections[i].name, ".rdata") == 0) sec = (int)i;
    }
    if (sec < 0) {
        uint32_t s = gt_obj_add_section(obj, ".rdata", GT_SEC_RDONLY, 1);
        if (s == (uint32_t)-1) return;
        sec = (int)s;
    }
    for (i = 0; i < n; i++) {
        const GtStrLit *lit = gt_front_string_at(i);
        uint32_t off;
        if (!lit) continue;
        off = gt_obj_reserve(obj, (uint32_t)sec, lit->len + 1);
        gt_obj_write_bytes(obj, (uint32_t)sec, off, lit->data, lit->len);
        gt_obj_write_bytes(obj, (uint32_t)sec, off + lit->len, "", 1);
        gt_obj_add_symbol(obj, lit->name, GT_SYM_LOCAL, (uint32_t)sec, off, NULL);
    }
}

/* ---------------- 用户模块 import 展开 ----------------
 * 文档第 12 节：import a.b.c / import "工具.gt" [as 别名]。
 * 这里在源码层展开：递归读入模块文件并拼接为同一编译单元；别名限定访问
 * （别名.函数）通过去掉前缀映射到扁平符号。 */

typedef struct ImpCtx {
    char **loaded; /* 已加载的模块路径 */
    uint32_t nloaded, caploaded;
    char **stack; /* 递归栈（环路检测） */
    uint32_t nstack, capstack;
    int errors;
    int depth;
} ImpCtx;

static char *imp_strdup(const char *s) {
    size_t n = strlen(s) + 1;
    char *d = (char *)malloc(n);
    if (d) memcpy(d, s, n);
    return d;
}

static const char *k_stdlib_mods[] = {"math",  "string", "file",   "os",   "json",  "toml",  "net",
                                      "http",  "web",    "sql",    "rand", "random", "crypto", "entropy",
                                      "session", "core", "ast",    "sys",  "io",    "time",  "decimal"};

static bool imp_is_stdlib(const char *n) {
    size_t i;
    for (i = 0; i < sizeof(k_stdlib_mods) / sizeof(k_stdlib_mods[0]); i++) {
        if (strcmp(n, k_stdlib_mods[i]) == 0) return true;
    }
    return false;
}

static char *imp_read_file(const char *path, long *out_len) {
    FILE *f = fopen(path, "rb");
    long len;
    char *buf;
    if (!f) return NULL;
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        return NULL;
    }
    len = ftell(f);
    if (len < 0) {
        fclose(f);
        return NULL;
    }
    fseek(f, 0, SEEK_SET);
    buf = (char *)malloc((size_t)len + 1);
    if (!buf) {
        fclose(f);
        return NULL;
    }
    if (len > 0 && fread(buf, 1, (size_t)len, f) != (size_t)len) {
        free(buf);
        fclose(f);
        return NULL;
    }
    buf[len] = '\0';
    fclose(f);
    if (out_len) *out_len = len;
    return buf;
}

static bool imp_stack_push(ImpCtx *c, const char *p) {
    uint32_t i;
    for (i = 0; i < c->nstack; i++) {
        if (strcmp(c->stack[i], p) == 0) return false; /* 环路 */
    }
    if (c->nstack == c->capstack) {
        c->capstack = c->capstack ? c->capstack * 2 : 8;
        c->stack = (char **)realloc(c->stack, sizeof(char *) * c->capstack);
    }
    c->stack[c->nstack++] = imp_strdup(p);
    return true;
}

static void imp_stack_pop(ImpCtx *c) {
    if (c->nstack) {
        free(c->stack[--c->nstack]);
    }
}

static bool imp_loaded(ImpCtx *c, const char *p) {
    uint32_t i;
    for (i = 0; i < c->nloaded; i++) {
        if (strcmp(c->loaded[i], p) == 0) return true;
    }
    return false;
}

static void imp_mark(ImpCtx *c, const char *p) {
    if (c->nloaded == c->caploaded) {
        c->caploaded = c->caploaded ? c->caploaded * 2 : 8;
        c->loaded = (char **)realloc(c->loaded, sizeof(char *) * c->caploaded);
    }
    c->loaded[c->nloaded++] = imp_strdup(p);
}

static void imp_ctx_free(ImpCtx *c) {
    uint32_t i;
    for (i = 0; i < c->nloaded; i++) free(c->loaded[i]);
    free(c->loaded);
    for (i = 0; i < c->nstack; i++) free(c->stack[i]);
    free(c->stack);
}

/* 拼接动态字符串 */
typedef struct SB {
    char *d;
    size_t n, cap;
} SB;

static void sb_add(SB *b, const char *s, size_t l) {
    if (b->n + l + 1 > b->cap) {
        size_t nc = b->cap ? b->cap : 256;
        while (nc < b->n + l + 1) nc *= 2;
        b->d = (char *)realloc(b->d, nc);
        b->cap = nc;
    }
    memcpy(b->d + b->n, s, l);
    b->n += l;
    b->d[b->n] = '\0';
}

static void sb_adds(SB *b, const char *s) { sb_add(b, s, strlen(s)); }

static char *imp_dir_of(const char *path) {
    const char *a = strrchr(path, '/');
    const char *b = strrchr(path, '\\');
    const char *cut = a > b ? a : b;
    char *d;
    size_t n;
    if (!cut) return imp_strdup(".");
    n = (size_t)(cut - path);
    if (n == 0) n = 1;
    d = (char *)malloc(n + 1);
    memcpy(d, path, n);
    d[n] = '\0';
    return d;
}

/* 以 base_dir 为根解析模块：a.b.c → a/b/c.gt | a/b/c/mod.gt；文件导入直接用路径 */
static char *imp_resolve(ImpCtx *c, const char *base_dir, char **segs, uint32_t nsegs, const char *file) {
    char rel[512];
    char cand[1024];
    uint32_t i;
    long len;
    char *txt;
    (void)c;
    if (file) {
        snprintf(cand, sizeof(cand), "%s/%s", base_dir, file);
        txt = imp_read_file(cand, &len);
        if (txt) {
            free(txt);
            return imp_strdup(cand);
        }
        txt = imp_read_file(file, &len);
        if (txt) {
            free(txt);
            return imp_strdup(file);
        }
        return NULL;
    }
    rel[0] = '\0';
    for (i = 0; i < nsegs; i++) {
        if (i) strncat(rel, "/", sizeof(rel) - strlen(rel) - 1);
        strncat(rel, segs[i], sizeof(rel) - strlen(rel) - 1);
    }
    snprintf(cand, sizeof(cand), "%s/%s.gt", base_dir, rel);
    txt = imp_read_file(cand, &len);
    if (txt) {
        free(txt);
        return imp_strdup(cand);
    }
    snprintf(cand, sizeof(cand), "%s/%s/mod.gt", base_dir, rel);
    txt = imp_read_file(cand, &len);
    if (txt) {
        free(txt);
        return imp_strdup(cand);
    }
    {
        const char *gp = getenv("GT_PATH");
        if (gp && *gp) {
            const char *p = gp;
            while (*p) {
                const char *end = strchr(p, ';');
                size_t n = end ? (size_t)(end - p) : strlen(p);
                if (n > 0 && n < 900) {
                    char dir[1024];
                    memcpy(dir, p, n);
                    dir[n] = '\0';
                    snprintf(cand, sizeof(cand), "%s/%s.gt", dir, rel);
                    txt = imp_read_file(cand, &len);
                    if (txt) {
                        free(txt);
                        return imp_strdup(cand);
                    }
                    snprintf(cand, sizeof(cand), "%s/%s/mod.gt", dir, rel);
                    txt = imp_read_file(cand, &len);
                    if (txt) {
                        free(txt);
                        return imp_strdup(cand);
                    }
                }
                if (!end) break;
                p = end + 1;
            }
        }
    }
    return NULL;
}

/* 去掉 `别名.` 前缀（仅当别名前不是标识符字符、后接标识符起始字符） */
static void imp_strip_prefix(char *line, const char *alias) {
    size_t al = strlen(alias);
    char *p = line;
    while ((p = strstr(p, alias)) != NULL) {
        size_t off = (size_t)(p - line);
        char prev = off ? line[off - 1] : ' ';
        char after = p[al + 1];
        bool prev_ok = !(isalnum((unsigned char)prev) || prev == '_' || (unsigned char)prev >= 0x80);
        bool after_ok = (isalnum((unsigned char)after) || after == '_' || (unsigned char)after >= 0x80);
        if (prev_ok && p[al] == '.' && after_ok) {
            memmove(p, p + al + 1, strlen(p + al + 1) + 1);
        } else {
            p += al;
        }
    }
}

static char *imp_process(ImpCtx *c, const char *name, const char *src, const char *base_dir);

/* 处理单个 import 行：返回需要保留的原文长度（保留则整行留下），并把模块源码写入 out */
static void imp_handle_line(ImpCtx *c, const char *name, const char *line, const char *base_dir, SB *out,
                            SB *prelude) {
    const char *p = line;
    char segs[16][96];
    char *segp[16];
    uint32_t nsegs = 0;
    char alias[128];
    char file[512];
    bool is_file = false;
    int i;
    char *path;
    char *mod_src;
    char *merged;
    while (*p == ' ' || *p == '\t') p++;
    if (strncmp(p, "import", 6) != 0) return;
    p += 6;
    if (*p != ' ' && *p != '\t') return;
    while (*p == ' ' || *p == '\t') p++;
    alias[0] = '\0';
    file[0] = '\0';
    if (*p == '"') {
        const char *q = p + 1;
        size_t k = 0;
        while (*q && *q != '"' && k + 1 < sizeof(file)) file[k++] = *q++;
        file[k] = '\0';
        is_file = true;
        if (*q == '"') q++;
        while (*q == ' ' || *q == '\t') q++;
        if (strncmp(q, "as", 2) == 0) {
            q += 2;
            while (*q == ' ' || *q == '\t') q++;
            {
                size_t k2 = 0;
                while (*q && *q != ' ' && *q != '\t' && k2 + 1 < sizeof(alias)) alias[k2++] = *q++;
                alias[k2] = '\0';
            }
        }
    } else {
        while (*p && *p != ' ' && *p != '\t' && *p != '\r') {
            if (*p == '.') {
                p++;
                continue;
            }
            if (nsegs < 16) {
                size_t k = 0;
                while (*p && *p != '.' && *p != ' ' && *p != '\t' && *p != '\r' && k + 1 < sizeof(segs[0])) {
                    segs[nsegs][k++] = *p++;
                }
                segs[nsegs][k] = '\0';
                if (k) nsegs++;
            } else {
                p++;
            }
        }
        while (*p == ' ' || *p == '\t') p++;
        if (nsegs > 0 && strcmp(segs[0], "c") == 0 && *p == '"') return; /* C 头：交给解析器忽略 */
        if (strncmp(p, "as", 2) == 0) {
            p += 2;
            while (*p == ' ' || *p == '\t') p++;
            {
                size_t k2 = 0;
                while (*p && *p != ' ' && *p != '\t' && k2 + 1 < sizeof(alias)) alias[k2++] = *p++;
                alias[k2] = '\0';
            }
        }
    }
    {
        uint32_t si;
        for (si = 0; si < nsegs; si++) segp[si] = segs[si];
    }
    if (is_file) {
        const char *base = strrchr(file, '/');
        const char *bs = strrchr(file, '\\');
        const char *leaf = base > bs ? base : bs;
        if (!alias[0]) {            size_t k;
            strncpy(alias, leaf ? leaf + 1 : file, sizeof(alias) - 1);
            alias[sizeof(alias) - 1] = '\0';
            k = strlen(alias);
            if (k > 3 && strcmp(alias + k - 3, ".gt") == 0) alias[k - 3] = '\0';
        }
    } else if (!alias[0] && nsegs) {
        strncpy(alias, segs[nsegs - 1], sizeof(alias) - 1);
        alias[sizeof(alias) - 1] = '\0';
    }
    if (!is_file && nsegs == 1 && imp_is_stdlib(segs[0])) {
        sb_adds(prelude, line);
        sb_adds(prelude, "\n");
        return;
    }
    if (!is_file && nsegs == 0) return;
    path = imp_resolve(c, base_dir, segp, nsegs, is_file ? file : NULL);
    if (!path) {
        gt_diag(GT_DIAG_ERROR, "%s: E004: 找不到模块 `%s`", name, is_file ? file : segs[0]);
        c->errors++;
        return;
    }
    if (imp_loaded(c, path) || !imp_stack_push(c, path)) {
        free(path);
        /* 已加载/环路：跳过；别名前缀仍要清理 */
        return;
    }
    mod_src = imp_read_file(path, NULL);
    if (!mod_src) {
        imp_stack_pop(c);
        free(path);
        return;
    }
    merged = imp_process(c, path, mod_src, imp_dir_of(path));
    free(mod_src);
    imp_stack_pop(c);
    imp_mark(c, path);
    if (merged) {
        sb_adds(out, merged);
        sb_adds(out, "\n");
        free(merged);
    }
    free(path);
    (void)i;
    /* 记录别名供调用方清理（通过 out 之后处理不了，这里追加一个标记行） */
    if (alias[0]) {
        sb_adds(prelude, "//@alias ");
        sb_adds(prelude, alias);
        sb_adds(prelude, "\n");
    }
}

static char *imp_process(ImpCtx *c, const char *name, const char *src, const char *base_dir) {
    SB body, prelude, mods;
    char *work;
    char *line;
    size_t i;
    uint32_t aliases_n = 0;
    char aliases[16][128];
    memset(&body, 0, sizeof(body));
    memset(&prelude, 0, sizeof(prelude));
    memset(&mods, 0, sizeof(mods));
    if (++c->depth > 32) {
        c->errors++;
        c->depth--;
        return NULL;
    }
    work = imp_strdup(src);
    /* 逐行：import 行处理，其余行保留（稍后做别名前缀清理） */
    line = work;
    while (line && *line) {
        char *nl = strchr(line, '\n');
        char *trim;
        if (nl) {
            if (nl > line && nl[-1] == '\r') nl[-1] = '\0';
            *nl = '\0';
        }
        trim = line;
        while (*trim == ' ' || *trim == '\t') trim++;
        if (strncmp(trim, "import", 6) == 0 && (trim[6] == ' ' || trim[6] == '\t')) {
            imp_handle_line(c, name, trim, base_dir, &mods, &prelude);
        } else {
            sb_adds(&body, line);
            sb_adds(&body, "\n");
        }
        if (!nl) break;
        line = nl + 1;
    }
    free(work);
    /* 从 prelude 中提取别名清单 */
    {
        char *p = prelude.d;
        while (p && *p) {
            char *nl = strchr(p, '\n');
            if (nl) *nl = '\0';
            if (strncmp(p, "//@alias ", 9) == 0 && aliases_n < 16) {
                strncpy(aliases[aliases_n], p + 9, sizeof(aliases[0]) - 1);
                aliases[aliases_n][sizeof(aliases[0]) - 1] = '\0';
                aliases_n++;
            } else if (p[0] && p[0] != '/' ) {
                /* 保留标准库 import 行到 body 头部 */
            }
            if (!nl) break;
            p = nl + 1;
        }
    }
    for (i = 0; i < aliases_n; i++) {
        long k;
        char *scan = body.d;
        (void)k;
        if (!scan) break;
        imp_strip_prefix(scan, aliases[i]);
    }
    {
        SB out;
        memset(&out, 0, sizeof(out));
        /* prelude 里的标准库 import 行保留（解析器会忽略，但保持语义可见） */
        if (prelude.d) {
            char *p = prelude.d;
            while (p && *p) {
                char *nl = strchr(p, '\n');
                if (nl) *nl = '\0';
                if (p[0] && strncmp(p, "//@alias ", 9) != 0) {
                    sb_adds(&out, p);
                    sb_adds(&out, "\n");
                }
                if (!nl) break;
                p = nl + 1;
            }
        }
        if (mods.d) sb_adds(&out, mods.d);
        if (body.d) sb_adds(&out, body.d);
        free(body.d);
        free(prelude.d);
        free(mods.d);
        c->depth--;
        return out.d ? out.d : imp_strdup("");
    }
}

char *gt_front_expand_imports(const char *name, const char *src, int *errors) {
    ImpCtx c;
    char *dir;
    char *out;
    memset(&c, 0, sizeof(c));
    dir = imp_dir_of(name ? name : ".");
    out = imp_process(&c, name ? name : "<source>", src, dir);
    free(dir);
    imp_ctx_free(&c);
    if (errors) *errors = c.errors;
    if (c.errors) {
        free(out);
        return NULL;
    }
    return out;
}

int gt_front_check_source(const char *name, const char *src) {
    int errors = 0;
    uint32_t n = 0, i;
    GtFunc **funcs = gt_front_lower_source(name, src, &n, &errors);

    if (!funcs) return errors ? errors : 1;
    for (i = 0; i < n; i++) {
        GtVerifyError verr;
        if (!gt_ir_verify(funcs[i], &verr)) {
            gt_diag(GT_DIAG_ERROR, "%s: 函数 `%s` 的 LIR 校验失败：%s", name ? name : "<source>", funcs[i]->name,
                    verr.msg);
            errors++;
        }
    }
    free_funcs(funcs, n);
    return errors;
}

int gt_front_build_source(const char *name, const char *src, const char *target_id, const char *out_path,
                          char *err, size_t errcap) {
    int errors = 0;
    uint32_t n = 0, i;
    GtFunc **funcs = gt_front_lower_source(name, src, &n, &errors);
    const GtAbi *abi;
    bool win, is_linux, bits32;
    GtObject *obj;
    const char *entry;
    int rc;

    if (!funcs) {
        if (err && errcap) snprintf(err, errcap, "前端错误（%d 个）\n", errors);
        return -1;
    }
    if (!has_main(funcs, n)) {
        gt_diag(GT_DIAG_ERROR, "%s:1:1: E102: 缺少入口函数 `main`", name ? name : "<source>");
        free_funcs(funcs, n);
        if (err && errcap) snprintf(err, errcap, "缺少入口函数 main\n");
        return -1;
    }
    abi = gt_abi_for_target(target_id ? target_id : gt_platform()->host_target);
    win = (abi->kind == GT_ABI_WIN64 || abi->kind == GT_ABI_WIN32);
    is_linux = !win;
    bits32 = (abi->bits == 32);

    /* 纯 C 后端：LIR → C → 内嵌 TCC（四目标各一份）→ 自带链接器 */
    if (gt_tcc_backend_available()) {
        const char *tid = target_id ? target_id : gt_platform()->host_target;
        if (strcmp(tid, "x86_64-win64") == 0 || strcmp(tid, "i686-win32") == 0 ||
            strcmp(tid, "x86_64-linux") == 0 || strcmp(tid, "i686-linux") == 0) {
            char *csrc = gt_cgen_source((const GtFunc *const *)funcs, n, (uint8_t)abi->bits);
            char *objpath;
            if (getenv("GT_DUMP_C")) {
                FILE *df = fopen("build/generated.c", "wb");
                if (df) {
                    fwrite(csrc, 1, strlen(csrc), df);
                    fclose(df);
                }
            }
            objpath = gt_tcc_compile_obj(csrc, tid, err, errcap);
            GtObject *rt;
            gt_cgen_free(csrc);
            if (!objpath) {
                free_funcs(funcs, n);
                return -1;
            }
            obj = gt_obj_read(objpath, err, errcap);
            if (!getenv("GT_KEEP_TMP")) remove(objpath);
            free(objpath);
            free_funcs(funcs, n);
            if (!obj) return -1;
            rt = gt_obj_new();
            if (!rt) {
                gt_obj_free(obj);
                return -1;
            }
            gt_obj_add_section(rt, ".text", GT_SEC_TEXT, 16);
            gt_rt_add_exit(rt, abi);
            gt_rt_add_write(rt, abi);
            if (win) gt_rt_add_start(rt, abi, "main");
            if (gt_obj_merge(obj, rt, err, errcap) != 0) {
                gt_obj_free(rt);
                gt_obj_free(obj);
                return -1;
            }
            gt_obj_free(rt);
            entry = win ? "__gt_start" : "main";
            if (bits32) {
                rc = is_linux ? gt_elf_link32(obj, out_path, entry, err, errcap)
                              : gt_pe_link32(obj, out_path, entry, err, errcap);
            } else {
                rc = is_linux ? gt_elf_link(obj, out_path, entry, err, errcap)
                              : gt_pe_link(obj, out_path, entry, err, errcap);
            }
            gt_obj_free(obj);
            return rc;
        }
    }

    if (bits32 && gt_front_used_floats()) {
        gt_diag(GT_DIAG_ERROR, "%s:1:1: E004: 32 位目标暂不支持浮点（旧后端限制）", name ? name : "<source>");
        free_funcs(funcs, n);
        if (err && errcap) snprintf(err, errcap, "32 位目标暂不支持浮点\n");
        return -1;
    }
    for (i = 0; i < n; i++) funcs[i]->bits = (uint8_t)abi->bits;
    if (getenv("GT_DUMP_LIR")) {
        for (i = 0; i < n; i++) gt_ir_dump(funcs[i], stderr);
    }

    obj = gt_codegen_build((const GtFunc *const *)funcs, n, abi, err, errcap);
    free_funcs(funcs, n);
    if (!obj) return -1;

    gt_rt_add_exit(obj, abi);
    gt_rt_add_puts(obj, abi);
    if (!bits32 && gt_front_used_floats()) gt_rt_add_floats(obj, abi);
    add_string_literals(obj);
    if (win) {
        gt_rt_add_start(obj, abi, "main");
        entry = "__gt_start";
    } else {
        entry = "main";
    }
    if (bits32) {
        rc = is_linux ? gt_elf_link32(obj, out_path, entry, err, errcap)
                      : gt_pe_link32(obj, out_path, entry, err, errcap);
    } else {
        rc = is_linux ? gt_elf_link(obj, out_path, entry, err, errcap)
                      : gt_pe_link(obj, out_path, entry, err, errcap);
    }
    gt_obj_free(obj);
    return rc;
}

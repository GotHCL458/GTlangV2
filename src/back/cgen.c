#include "gt_cgen.h"

#include "gt_diag.h"
#include "gt_front.h"
#include "gt_ir.h"
#include "gt_nasm.h"

#include <stdarg.h>

/* LIR → 可移植 C 源码（含 C 运行时）。所有虚拟寄存器都映射为 u64 数组元素；
 * 控制流用 goto/label；调用保留符号名（用户函数改名为 gtf_<idx>）。
 * 内联汇编（GT_OP_ASM）由内嵌 NASM 发行版汇编为机器码，以 .text 段静态数组承载，
 * 调用点按函数指针间接调用。 */

typedef struct CgAsm {
    const char *text;
    uint8_t *code;
    uint32_t len;
} CgAsm;

typedef struct Cg {
    GtBuf *b;
    const GtFunc *const *funcs;
    uint32_t nfuncs;
    uint8_t bits;
    char **externs;
    uint32_t nexterns;
    CgAsm *asms;
    uint32_t nasms;
} Cg;

static void o(Cg *c, const char *s) { gt_buf_add(c->b, s, strlen(s)); }

static void of(Cg *c, const char *fmt, ...) {
    char t[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(t, sizeof(t), fmt, ap);
    va_end(ap);
    o(c, t);
}

/* ---------------- C 运行时 ---------------- */

static const char *k_runtime =
    "typedef unsigned long long u64;\n"
    "typedef long long i64;\n"
    "typedef unsigned int u32;\n"
    "typedef union { double d; u64 u; } gt_f64;\n"
    "typedef union { float f; u32 u; } gt_f32;\n"
    "extern void __gt_write(gt_word, gt_word);\n"
    "static u64 gt_pv(const void *p) { return (u64)p; }\n"
    "static void gt_wb(const char *s, u64 n) { __gt_write((gt_word)gt_pv(s), (gt_word)n); }\n"
    "static void gt_ws(const char *s) { u64 n = 0; while (s[n]) n++; gt_wb(s, n); }\n"
    "static u64 __gt_puts(u64 p) { gt_ws((const char *)p); return 0; }\n"
    "static u64 __gt_udiv(u64 a, u64 b) {\n"
    "    u64 q = 0, r = 0; int i;\n"
    "    if (!b) return 0;\n"
    "    for (i = 63; i >= 0; i--) {\n"
    "        r = (r << 1) | ((a >> i) & 1ULL);\n"
    "        if (r >= b) { r -= b; q |= (1ULL << i); }\n"
    "    }\n"
    "    return q;\n"
    "}\n"
    "static u64 __gt_umod(u64 a, u64 b) {\n"
    "    u64 r = 0; int i;\n"
    "    if (!b) return 0;\n"
    "    for (i = 63; i >= 0; i--) {\n"
    "        r = (r << 1) | ((a >> i) & 1ULL);\n"
    "        if (r >= b) r -= b;\n"
    "    }\n"
    "    return r;\n"
    "}\n"
    "static u64 __lshrdi3(u64 a, int n) {\n"
    "    u64 r = a; if (n <= 0) return r; if (n >= 64) return 0;\n"
    "    while (n-- > 0) r >>= 1;\n"
    "    return r;\n"
    "}\n"
    "static u64 __ashldi3(u64 a, int n) {\n"
    "    u64 r = a; if (n <= 0) return r; if (n >= 64) return 0;\n"
    "    while (n-- > 0) r <<= 1;\n"
    "    return r;\n"
    "}\n"
    "static i64 __ashrdi3(i64 a, int n) {\n"
    "    i64 r = a; if (n <= 0) return r; if (n >= 64) return a < 0 ? -1 : 0;\n"
    "    while (n-- > 0) r >>= 1;\n"
    "    return r;\n"
    "}\n"
    "static u64 __fixunsdfdi(double d) {\n"
    "    u64 v = 0; int i; double p = 9223372036854775808.0;\n"
    "    if (d <= 0.0) return 0;\n"
    "    for (i = 63; i >= 0; i--) {\n"
    "        if (d >= p) { d -= p; v |= (1ULL << i); }\n"
    "        p *= 0.5;\n"
    "    }\n"
    "    return v;\n"
    "}\n"
    "static i64 __fixdfdi(double d) {\n"
    "    int neg = d < 0.0; u64 u;\n"
    "    if (neg) d = -d;\n"
    "    u = __fixunsdfdi(d);\n"
    "    if (neg) return u >= 9223372036854775808ULL ? (-9223372036854775807LL - 1) : -(i64)u;\n"
    "    return u >= 9223372036854775808ULL ? 9223372036854775807LL : (i64)u;\n"
    "}\n"
    "static double __floatundidf(u64 u) {\n"
    "    double r = 0.0; int i;\n"
    "    for (i = 63; i >= 0; i--) { r *= 2.0; if ((u >> i) & 1ULL) r += 1.0; }\n"
    "    return r;\n"
    "}\n"
    "static double __floatdidf(i64 v) {\n"
    "    u64 u; int neg = v < 0;\n"
    "    u = neg ? (u64)(-(v + 1)) + 1 : (u64)v;\n"
    "    return neg ? -__floatundidf(u) : __floatundidf(u);\n"
    "}\n"
    "static i64 __fixsfdi(float f) { return __fixdfdi((double)f); }\n"
    "static u64 __fixunssfdi(float f) { return __fixunsdfdi((double)f); }\n"
    "static float __floatdisf(i64 v) { return (float)__floatdidf(v); }\n"
    "static float __floatundisf(u64 v) { return (float)__floatundidf(v); }\n"
    "static int __fixdfsi(double d) { return (int)d; }\n"
    "static unsigned int __fixunsdfsi(double d) { return (unsigned int)d; }\n"
    "static int __fixsfsi(float f) { return (int)f; }\n"
    "static unsigned int __fixunssfsi(float f) { return (unsigned int)f; }\n"
    "static double __floatsidf(int i) { return (double)i; }\n"
    "static float __floatsisf(int i) { return (float)i; }\n"
    "static double __floatunsidf(unsigned int u) { return (double)u; }\n"
    "static float __floatunsisf(unsigned int u) { return (float)u; }\n"
    "static u64 __udivdi3(u64 a, u64 b) { return __gt_udiv(a, b); }\n"
    "static u64 __umoddi3(u64 a, u64 b) { return __gt_umod(a, b); }\n"
    "static i64 __divdi3(i64 a, i64 b) {\n"
    "    int neg = ((a < 0) != (b < 0)); u64 ua, ub, q;\n"
    "    ua = a < 0 ? (u64)(-(a + 1)) + 1 : (u64)a;\n"
    "    ub = b < 0 ? (u64)(-(b + 1)) + 1 : (u64)b;\n"
    "    q = __gt_udiv(ua, ub);\n"
    "    return neg ? -(i64)q : (i64)q;\n"
    "}\n"
    "static i64 __moddi3(i64 a, i64 b) {\n"
    "    int neg = (a < 0); u64 ua, ub, r;\n"
    "    ua = a < 0 ? (u64)(-(a + 1)) + 1 : (u64)a;\n"
    "    ub = b < 0 ? (u64)(-(b + 1)) + 1 : (u64)b;\n"
    "    r = __gt_umod(ua, ub);\n"
    "    return neg ? -(i64)r : (i64)r;\n"
    "}\n"
    "static u64 __gt_puti(u64 v) {\n"
    "    char b[32]; int n = 0; i64 x = (i64)v; u64 u; int neg = 0;\n"
    "    if (x < 0) { neg = 1; u = (u64)(-(x + 1)) + 1; } else u = (u64)x;\n"
    "    do { b[n++] = (char)('0' + (int)(u % 10)); u /= 10; } while (u);\n"
    "    if (neg) b[n++] = '-';\n"
    "    while (n > 0) { n--; gt_wb(&b[n], 1); }\n"
    "    return 0;\n"
    "}\n"
    "static u64 gt_ld(u64 a, u64 sz) {\n"
    "    if (sz == 1) return *(unsigned char *)(u64)a;\n"
    "    if (sz == 2) return *(unsigned short *)(u64)a;\n"
    "    if (sz == 4) return *(unsigned int *)(u64)a;\n"
    "    return *(u64 *)(u64)a;\n"
    "}\n"
    "static void gt_st(u64 a, u64 v, u64 sz) {\n"
    "    if (sz == 1) *(unsigned char *)(u64)a = (unsigned char)v;\n"
    "    else if (sz == 2) *(unsigned short *)(u64)a = (unsigned short)v;\n"
    "    else if (sz == 4) *(unsigned int *)(u64)a = (unsigned int)v;\n"
    "    else *(u64 *)(u64)a = v;\n"
    "}\n"
    "static void gt_trap(void) { *(volatile int *)(u64)0 = 0; }\n"
    "static u64 __gt_f64_add(u64 a, u64 b) { gt_f64 x, y; x.u = a; y.u = b; x.d += y.d; return x.u; }\n"
    "static u64 __gt_f64_sub(u64 a, u64 b) { gt_f64 x, y; x.u = a; y.u = b; x.d -= y.d; return x.u; }\n"
    "static u64 __gt_f64_mul(u64 a, u64 b) { gt_f64 x, y; x.u = a; y.u = b; x.d *= y.d; return x.u; }\n"
    "static u64 __gt_f64_div(u64 a, u64 b) { gt_f64 x, y; x.u = a; y.u = b; x.d /= y.d; return x.u; }\n"
    "static u64 __gt_f64_floordiv(u64 a, u64 b) {\n"
    "    gt_f64 x, y, z; i64 t; x.u = a; y.u = b; x.d /= y.d; t = (i64)x.d;\n"
    "    if ((double)t > x.d) t--;\n"
    "    z.d = (double)t; return z.u;\n"
    "}\n"
    "static u64 __gt_f64_eq(u64 a, u64 b) { gt_f64 x, y; x.u = a; y.u = b; return x.d == y.d; }\n"
    "static u64 __gt_f64_ne(u64 a, u64 b) { gt_f64 x, y; x.u = a; y.u = b; return x.d != y.d; }\n"
    "static u64 __gt_f64_lt(u64 a, u64 b) { gt_f64 x, y; x.u = a; y.u = b; return x.d < y.d; }\n"
    "static u64 __gt_f64_le(u64 a, u64 b) { gt_f64 x, y; x.u = a; y.u = b; return x.d <= y.d; }\n"
    "static u64 __gt_f64_gt(u64 a, u64 b) { gt_f64 x, y; x.u = a; y.u = b; return x.d > y.d; }\n"
    "static u64 __gt_f64_ge(u64 a, u64 b) { gt_f64 x, y; x.u = a; y.u = b; return x.d >= y.d; }\n"
    "static u64 __gt_f32_add(u64 a, u64 b) { gt_f32 x, y; x.u = (u32)a; y.u = (u32)b; x.f += y.f; return (u64)x.u; }\n"
    "static u64 __gt_f32_sub(u64 a, u64 b) { gt_f32 x, y; x.u = (u32)a; y.u = (u32)b; x.f -= y.f; return (u64)x.u; }\n"
    "static u64 __gt_f32_mul(u64 a, u64 b) { gt_f32 x, y; x.u = (u32)a; y.u = (u32)b; x.f *= y.f; return (u64)x.u; }\n"
    "static u64 __gt_f32_div(u64 a, u64 b) { gt_f32 x, y; x.u = (u32)a; y.u = (u32)b; x.f /= y.f; return (u64)x.u; }\n"
    "static u64 __gt_f32_floordiv(u64 a, u64 b) {\n"
    "    gt_f32 x, y; i64 t; x.u = (u32)a; y.u = (u32)b; x.f /= y.f; t = (i64)x.f;\n"
    "    if ((float)t > x.f) t--;\n"
    "    x.f = (float)t; return (u64)x.u;\n"
    "}\n"
    "static u64 __gt_f32_eq(u64 a, u64 b) { gt_f32 x, y; x.u = (u32)a; y.u = (u32)b; return x.f == y.f; }\n"
    "static u64 __gt_f32_ne(u64 a, u64 b) { gt_f32 x, y; x.u = (u32)a; y.u = (u32)b; return x.f != y.f; }\n"
    "static u64 __gt_f32_lt(u64 a, u64 b) { gt_f32 x, y; x.u = (u32)a; y.u = (u32)b; return x.f < y.f; }\n"
    "static u64 __gt_f32_le(u64 a, u64 b) { gt_f32 x, y; x.u = (u32)a; y.u = (u32)b; return x.f <= y.f; }\n"
    "static u64 __gt_f32_gt(u64 a, u64 b) { gt_f32 x, y; x.u = (u32)a; y.u = (u32)b; return x.f > y.f; }\n"
    "static u64 __gt_f32_ge(u64 a, u64 b) { gt_f32 x, y; x.u = (u32)a; y.u = (u32)b; return x.f >= y.f; }\n"
    "static u64 __gt_i2f64(u64 v) { gt_f64 x; x.d = (double)(i64)v; return x.u; }\n"
    "static u64 __gt_i2f32(u64 v) { gt_f32 x; x.f = (float)(i64)v; return (u64)x.u; }\n"
    "static u64 __gt_f64_i(u64 v) { gt_f64 x; x.u = v; return (u64)(i64)x.d; }\n"
    "static u64 __gt_f32_i(u64 v) { gt_f32 x; x.u = (u32)v; return (u64)(i64)x.f; }\n"
    "static u64 __gt_f64_f32(u64 v) { gt_f64 x; gt_f32 y; x.u = v; y.f = (float)x.d; return (u64)y.u; }\n"
    "static u64 __gt_f32_f64(u64 v) { gt_f32 x; gt_f64 y; x.u = (u32)v; y.d = (double)x.f; return y.u; }\n"
    "static u64 __gt_f64_bool(u64 v) { gt_f64 x; x.u = v; return x.d != 0.0; }\n"
    "static u64 __gt_f32_bool(u64 v) { gt_f32 x; x.u = (u32)v; return x.f != 0.0f; }\n"
    "static int gt_fmt(double x, char *o) {\n"
    "    gt_f64 g; u64 bits; int n = 0, sign; double a, orig; int e = 0;\n"
    "    g.d = x; bits = g.u;\n"
    "    if (((bits >> 52) & 0x7ff) == 0x7ff) {\n"
    "        if ((bits & 0xfffffffffffffull) != 0) { o[0] = 'n'; o[1] = 'a'; o[2] = 'n'; return 3; }\n"
    "        sign = (int)(bits >> 63); if (sign) o[n++] = '-';\n"
    "        o[n++] = 'i'; o[n++] = 'n'; o[n++] = 'f'; return n;\n"
    "    }\n"
    "    sign = (int)(bits >> 63); if (sign) o[n++] = '-';\n"
    "    if ((bits << 1) == 0) { o[n++] = '0'; return n; }\n"
    "    a = sign ? -x : x; orig = a;\n"
    "    while (a >= 10.0) { a /= 10.0; e++; }\n"
    "    while (a < 1.0) { a *= 10.0; e--; }\n"
    "    if (e >= -4 && e < 6) {\n"
    "        int k = 5 - e; long long sc = 1; long long s; char d[20]; int dn = 0; int p = e + 1; int i;\n"
    "        while (k-- > 0) sc *= 10;\n"
    "        s = (long long)(orig * (double)sc + 0.5);\n"
    "        if (s < 1000000LL) {\n"
    "            do { d[dn++] = (char)('0' + (int)(s % 10)); s /= 10; } while (s && dn < 19);\n"
    "            while (dn < 6) d[dn++] = '0';\n"
    "            if (p <= 0) {\n"
    "                int z = -p;\n"
    "                o[n++] = '0'; o[n++] = '.';\n"
    "                while (z-- > 0) o[n++] = '0';\n"
    "                for (i = 0; i < 6; i++) o[n++] = d[5 - i];\n"
    "            } else {\n"
    "                for (i = 0; i < p; i++) o[n++] = d[dn - 1 - i];\n"
    "                if (p < 6) { o[n++] = '.'; for (i = p; i < 6; i++) o[n++] = d[dn - 1 - i]; }\n"
    "            }\n"
    "            { int dot = -1, j; for (j = 0; j < n; j++) if (o[j] == '.') { dot = j; break; }\n"
    "              if (dot >= 0) { while (n > dot + 1 && o[n - 1] == '0') n--; if (n == dot + 1) n = dot; } }\n"
    "            return n;\n"
    "        }\n"
    "    }\n"
    "    {\n"
    "        long long s = (long long)(a * 1000000.0 + 0.5); char d[8]; int dn = 0; int i;\n"
    "        if (s >= 10000000LL) { s /= 10; e++; }\n"
    "        do { d[dn++] = (char)('0' + (int)(s % 10)); s /= 10; } while (s && dn < 7);\n"
    "        while (dn < 7) d[dn++] = '0';\n"
    "        o[n++] = d[6];\n"
    "        { int last = 0; for (i = 0; i < 6; i++) if (d[5 - i] != '0') last = i + 1;\n"
    "          if (last) { o[n++] = '.'; for (i = 0; i < last; i++) o[n++] = d[5 - i]; } }\n"
    "        o[n++] = 'e'; o[n++] = e < 0 ? '-' : '+';\n"
    "        { int ae = e < 0 ? -e : e; char ed[4]; int en = 0;\n"
    "          do { ed[en++] = (char)('0' + ae % 10); ae /= 10; } while (ae);\n"
    "          while (en < 2) ed[en++] = '0';\n"
    "          while (en > 0) o[n++] = ed[--en]; }\n"
    "        return n;\n"
    "    }\n"
    "}\n"
    "static u64 __gt_putf64(u64 v) { gt_f64 x; char b[80]; int n; x.u = v; n = gt_fmt(x.d, b); gt_wb(b, (u64)n); return 0; }\n"
    "static u64 __gt_putf32(u64 v) { gt_f32 x; gt_f64 y; char b[80]; int n; x.u = (u32)v; y.d = (double)x.f;"
    " n = gt_fmt(y.d, b); gt_wb(b, (u64)n); return 0; }\n"
    "\n"
    "static unsigned char gt_arena[1048576];\n"
    "static unsigned int gt_arena_used;\n"
    "static u64 gt_alloc(u64 n) {\n"
    "    unsigned int p;\n"
    "    gt_arena_used = (gt_arena_used + 7u) & ~7u;\n"
    "    p = gt_arena_used;\n"
    "    gt_arena_used += (unsigned int)n;\n"
    "    if (gt_arena_used > 1048576u) gt_trap();\n"
    "    return (u64)gt_arena + (u64)p;\n"
    "}\n"
    "static u64 gt_slen(u64 p) { const char *s = (const char *)p; u64 n = 0; while (s[n]) n++; return n; }\n"
    "static u64 __gt_str_len(u64 p) { return gt_slen(p); }\n"
    "static u64 __gt_str_concat(u64 a, u64 b) {\n"
    "    const char *x = (const char *)a; const char *y = (const char *)b;\n"
    "    unsigned int la = 0, lb = 0, i; u64 p; char *o;\n"
    "    while (x[la]) la++;\n"
    "    while (y[lb]) lb++;\n"
    "    p = gt_alloc((u64)(la + lb) + 1); o = (char *)p;\n"
    "    for (i = 0; i < la; i++) o[i] = x[i];\n"
    "    for (i = 0; i < lb; i++) o[la + i] = y[i];\n"
    "    o[la + lb] = 0;\n"
    "    return p;\n"
    "}\n"
    "static u64 __gt_str_eq(u64 a, u64 b) {\n"
    "    const char *x = (const char *)a; const char *y = (const char *)b;\n"
    "    while (*x && *y && *x == *y) { x++; y++; }\n"
    "    return *x == *y;\n"
    "}\n"
    "static u64 __gt_str_ne(u64 a, u64 b) { return __gt_str_eq(a, b) ? 0 : 1; }\n"
    "static u64 __gt_str_index(u64 a, u64 i) {\n"
    "    const char *s = (const char *)a; int n = 0, k = (int)i;\n"
    "    while (s[n]) n++;\n"
    "    if (k < 0) k += n;\n"
    "    if (k < 0 || k >= n) { gt_trap(); return 0; }\n"
    "    return (unsigned char)s[k];\n"
    "}\n"
    "static u64 __gt_str_slice(u64 a, u64 lo, u64 hi) {\n"
    "    const char *s = (const char *)a; int n = 0, l = (int)lo, h = (int)hi, i; char *o; u64 p;\n"
    "    while (s[n]) n++;\n"
    "    if (l < 0) l += n; if (h < 0) h += n;\n"
    "    if (l < 0) l = 0; if (h > n) h = n; if (h < l) h = l;\n"
    "    p = gt_alloc((u64)(h - l) + 1); o = (char *)p;\n"
    "    for (i = 0; i < h - l; i++) o[i] = s[l + i];\n"
    "    o[h - l] = 0;\n"
    "    return p;\n"
    "}\n"
    "static u64 __gt_int_str(u64 v) {\n"
    "    char b[32]; int n = 0, i; i64 x = (i64)v; u64 u; int neg = 0; char *o;\n"
    "    if (x < 0) { neg = 1; u = (u64)(-(x + 1)) + 1; } else u = (u64)x;\n"
    "    do { b[n++] = (char)('0' + (int)(u % 10)); u /= 10; } while (u);\n"
    "    if (neg) b[n++] = '-';\n"
    "    o = (char *)gt_alloc((u64)n + 1);\n"
    "    for (i = 0; i < n; i++) o[i] = b[n - 1 - i];\n"
    "    o[n] = 0;\n"
    "    return (u64)o;\n"
    "}\n"
    "static u64 __gt_bool_str(u64 v) {\n"
    "    const char *t = v ? \"true\" : \"false\"; int n = v ? 4 : 5; int i; char *o = (char *)gt_alloc((u64)n + 1);\n"
    "    for (i = 0; i < n; i++) o[i] = t[i];\n"
    "    o[n] = 0;\n"
    "    return (u64)o;\n"
    "}\n"
    "static u64 __gt_f64_str(u64 v) {\n"
    "    gt_f64 x; char b[80]; int n, i; char *o; x.u = v; n = gt_fmt(x.d, b);\n"
    "    o = (char *)gt_alloc((u64)n + 1); for (i = 0; i < n; i++) o[i] = b[i]; o[n] = 0; return (u64)o;\n"
    "}\n"
    "static u64 __gt_f32_str(u64 v) {\n"
    "    gt_f32 x; gt_f64 y; char b[80]; int n, i; char *o; x.u = (u32)v; y.d = (double)x.f; n = gt_fmt(y.d, b);\n"
    "    o = (char *)gt_alloc((u64)n + 1); for (i = 0; i < n; i++) o[i] = b[i]; o[n] = 0; return (u64)o;\n"
    "}\n"
    "static u64 __gt_str_int(u64 p) {\n"
    "    const char *s = (const char *)p; i64 sign = 1; u64 v = 0; int any = 0;\n"
    "    while (*s == ' ' || *s == '\\t' || *s == '\\n' || *s == '\\r') s++;\n"
    "    if (*s == '-') { sign = -1; s++; } else if (*s == '+') s++;\n"
    "    while (*s >= '0' && *s <= '9') { v = v * 10 + (u64)(*s - '0'); s++; any = 1; }\n"
    "    if (!any) return 0;\n"
    "    return sign < 0 ? (u64)(-(i64)v) : v;\n"
    "}\n"
    "static u64 __gt_str_f64(u64 p) {\n"
    "    const char *s = (const char *)p; int sign = 1, any = 0, esign = 1, k; double v = 0.0, scale = 1.0;\n"
    "    gt_f64 r;\n"
    "    while (*s == ' ' || *s == '\\t' || *s == '\\n' || *s == '\\r') s++;\n"
    "    if (*s == '-') { sign = -1; s++; } else if (*s == '+') s++;\n"
    "    while (*s >= '0' && *s <= '9') { v = v * 10.0 + (double)(*s - '0'); s++; any = 1; }\n"
    "    if (*s == '.') {\n"
    "        s++;\n"
    "        while (*s >= '0' && *s <= '9') { scale *= 0.1; v += (double)(*s - '0') * scale; s++; any = 1; }\n"
    "    }\n"
    "    if (any && (*s == 'e' || *s == 'E')) {\n"
    "        int e = 0, ea = 0; s++;\n"
    "        if (*s == '-') { esign = -1; s++; } else if (*s == '+') s++;\n"
    "        while (*s >= '0' && *s <= '9') { e = e * 10 + (*s - '0'); s++; ea = 1; }\n"
    "        if (ea) { for (k = 0; k < e; k++) { if (esign < 0) v /= 10.0; else v *= 10.0; } }\n"
    "    }\n"
    "    if (!any) return 0;\n"
    "    r.d = sign < 0 ? -v : v;\n"
    "    return r.u;\n"
    "}\n"
    "static u64 __gt_str_bool(u64 p) { return ((const char *)p)[0] != 0; }\n"
    "\n"
    "/* ---------------- 容器（list / set / map） ---------------- */\n"
    "typedef struct { u64 *d; u64 n; u64 cap; } GtVec;\n"
    "typedef struct { GtVec k; GtVec v; } GtMap;\n"
    "static GtVec *gt_vnew(void) {\n"
    "    GtVec *p = (GtVec *)gt_alloc(sizeof(GtVec));\n"
    "    p->d = (u64 *)0; p->n = 0; p->cap = 0;\n"
    "    return p;\n"
    "}\n"
    "static void gt_vgrow(GtVec *p) {\n"
    "    u64 nc = p->cap ? p->cap * 2 : 8; u64 *nd = (u64 *)gt_alloc(nc * 8); u64 i;\n"
    "    for (i = 0; i < p->n; i++) nd[i] = p->d[i];\n"
    "    p->d = nd; p->cap = nc;\n"
    "}\n"
    "static void gt_vpush(GtVec *p, u64 v) { if (p->n == p->cap) gt_vgrow(p); p->d[p->n++] = v; }\n"
    "static u64 gt_vget(GtVec *p, i64 i) {\n"
    "    if (i < 0) i += (i64)p->n;\n"
    "    if (i < 0 || (u64)i >= p->n) { gt_trap(); return 0; }\n"
    "    return p->d[i];\n"
    "}\n"
    "static u64 gt_vfind(GtVec *p, u64 v) {\n"
    "    u64 i; for (i = 0; i < p->n; i++) { if (p->d[i] == v) return i; } return ~(u64)0;\n"
    "}\n"
    "static u64 __gt_list_new(void) { return (u64)gt_vnew(); }\n"
    "static u64 __gt_list_len(u64 h) { return h ? ((GtVec *)h)->n : 0; }\n"
    "static u64 __gt_list_push(u64 h, u64 v) { if (h) gt_vpush((GtVec *)h, v); return 0; }\n"
    "static u64 __gt_list_pop(u64 h) { GtVec *p = (GtVec *)h; if (!p || !p->n) return 0; return p->d[--p->n]; }\n"
    "static u64 __gt_list_get(u64 h, u64 i) { return h ? gt_vget((GtVec *)h, (i64)i) : 0; }\n"
    "static u64 __gt_list_set(u64 h, u64 i, u64 v) {\n"
    "    GtVec *p = (GtVec *)h; i64 k = (i64)i;\n"
    "    if (!p) return 0;\n"
    "    if (k < 0) k += (i64)p->n;\n"
    "    if (k < 0 || (u64)k >= p->n) { gt_trap(); return 0; }\n"
    "    p->d[k] = v; return 0;\n"
    "}\n"
    "static u64 __gt_list_slice(u64 h, u64 lo, u64 hi) {\n"
    "    GtVec *p = (GtVec *)h; GtVec *r; i64 l = (i64)lo, e = (i64)hi, i;\n"
    "    if (!p) return __gt_list_new();\n"
    "    if (l < 0) l += (i64)p->n;\n"
    "    if (e < 0) e += (i64)p->n;\n"
    "    if (l < 0) l = 0;\n"
    "    if (e > (i64)p->n) e = (i64)p->n;\n"
    "    if (e < l) e = l;\n"
    "    r = gt_vnew();\n"
    "    for (i = l; i < e; i++) gt_vpush(r, p->d[i]);\n"
    "    return (u64)r;\n"
    "}\n"
    "static u64 __gt_list_remove(u64 h, u64 i) {\n"
    "    GtVec *p = (GtVec *)h; i64 k = (i64)i; u64 j;\n"
    "    if (!p) return 0;\n"
    "    if (k < 0) k += (i64)p->n;\n"
    "    if (k < 0 || (u64)k >= p->n) return 0;\n"
    "    for (j = (u64)k; j + 1 < p->n; j++) p->d[j] = p->d[j + 1];\n"
    "    p->n--;\n"
    "    return 0;\n"
    "}\n"
    "static u64 __gt_set_new(void) { return (u64)gt_vnew(); }\n"
    "static u64 __gt_list_has(u64 h, u64 v) { if (!h) return 0; return gt_vfind((GtVec *)h, v) != ~(u64)0; }\n"
    "static u64 __gt_set_len(u64 h) { return h ? ((GtVec *)h)->n : 0; }\n"
    "static u64 __gt_set_at(u64 h, u64 i) { return h ? gt_vget((GtVec *)h, (i64)i) : 0; }\n"
    "static u64 __gt_set_has(u64 h, u64 v) {\n"
    "    if (!h) return 0;\n"
    "    return gt_vfind((GtVec *)h, v) != ~(u64)0;\n"
    "}\n"
    "static u64 __gt_set_insert(u64 h, u64 v) {\n"
    "    GtVec *p = (GtVec *)h;\n"
    "    if (!p) return 0;\n"
    "    if (gt_vfind(p, v) == ~(u64)0) gt_vpush(p, v);\n"
    "    return 0;\n"
    "}\n"
    "static u64 __gt_set_remove(u64 h, u64 v) {\n"
    "    GtVec *p = (GtVec *)h; u64 i, j;\n"
    "    if (!p) return 0;\n"
    "    i = gt_vfind(p, v);\n"
    "    if (i == ~(u64)0) return 0;\n"
    "    for (j = i; j + 1 < p->n; j++) p->d[j] = p->d[j + 1];\n"
    "    p->n--;\n"
    "    return 0;\n"
    "}\n"
    "static u64 __gt_map_new(void) {\n"
    "    GtMap *m = (GtMap *)gt_alloc(sizeof(GtMap));\n"
    "    GtVec *k = gt_vnew(); GtVec *v = gt_vnew();\n"
    "    m->k.d = k->d; m->k.n = k->n; m->k.cap = k->cap;\n"
    "    m->v.d = v->d; m->v.n = v->n; m->v.cap = v->cap;\n"
    "    return (u64)m;\n"
    "}\n"
    "static u64 __gt_map_len(u64 h) { return h ? ((GtMap *)h)->k.n : 0; }\n"
    "static u64 __gt_map_get(u64 h, u64 key) {\n"
    "    GtMap *m = (GtMap *)h; u64 i;\n"
    "    if (!m) return 0;\n"
    "    i = gt_vfind(&m->k, key);\n"
    "    if (i == ~(u64)0) return 0;\n"
    "    return m->v.d[i];\n"
    "}\n"
    "static u64 __gt_map_has(u64 h, u64 key) {\n"
    "    GtMap *m = (GtMap *)h;\n"
    "    if (!m) return 0;\n"
    "    return gt_vfind(&m->k, key) != ~(u64)0;\n"
    "}\n"
    "static u64 __gt_map_insert(u64 h, u64 key, u64 val) {\n"
    "    GtMap *m = (GtMap *)h; u64 i;\n"
    "    if (!m) return 0;\n"
    "    i = gt_vfind(&m->k, key);\n"
    "    if (i == ~(u64)0) { gt_vpush(&m->k, key); gt_vpush(&m->v, val); }\n"
    "    else m->v.d[i] = val;\n"
    "    return 0;\n"
    "}\n"
    "static u64 __gt_map_remove(u64 h, u64 key) {\n"
    "    GtMap *m = (GtMap *)h; u64 i, j;\n"
    "    if (!m) return 0;\n"
    "    i = gt_vfind(&m->k, key);\n"
    "    if (i == ~(u64)0) return 0;\n"
    "    for (j = i; j + 1 < m->k.n; j++) { m->k.d[j] = m->k.d[j + 1]; m->v.d[j] = m->v.d[j + 1]; }\n"
    "    m->k.n--; m->v.n--;\n"
    "    return 0;\n"
    "}\n"
    "static u64 __gt_map_key_at(u64 h, u64 i) { GtMap *m = (GtMap *)h; if (!m) return 0; return gt_vget(&m->k, (i64)i); }\n"
    "static u64 __gt_map_val_at(u64 h, u64 i) { GtMap *m = (GtMap *)h; if (!m) return 0; return gt_vget(&m->v, (i64)i); }\n"
    "static u64 __gt_map_keys(u64 h) {\n"
    "    GtMap *m = (GtMap *)h; GtVec *r = gt_vnew(); u64 i;\n"
    "    if (!m) return (u64)r;\n"
    "    for (i = 0; i < m->k.n; i++) gt_vpush(r, m->k.d[i]);\n"
    "    return (u64)r;\n"
    "}\n"
    "static u64 __gt_map_values(u64 h) {\n"
    "    GtMap *m = (GtMap *)h; GtVec *r = gt_vnew(); u64 i;\n"
    "    if (!m) return (u64)r;\n"
    "    for (i = 0; i < m->v.n; i++) gt_vpush(r, m->v.d[i]);\n"
    "    return (u64)r;\n"
    "}\n"
    "static u64 __gt_range(u64 n) {\n"
    "    GtVec *r = gt_vnew(); u64 i;\n"
    "    for (i = 0; i < n; i++) gt_vpush(r, i);\n"
    "    return (u64)r;\n"
    "}\n"
    "static u64 __gt_range2(u64 a, u64 b) {\n"
    "    GtVec *r = gt_vnew(); i64 i, e = (i64)b;\n"
    "    for (i = (i64)a; i < e; i++) gt_vpush(r, (u64)i);\n"
    "    return (u64)r;\n"
    "}\n"
    "\n"
    "/* ---------------- 数值与字符串内置 ---------------- */\n"
    "static u64 __gt_iabs(u64 v) { i64 x = (i64)v; return (u64)(x < 0 ? -x : x); }\n"
    "static u64 __gt_min2(u64 a, u64 b) { return (i64)a < (i64)b ? a : b; }\n"
    "static u64 __gt_max2(u64 a, u64 b) { return (i64)a > (i64)b ? a : b; }\n"
    "static u64 __gt_f64_abs(u64 v) { return v & 0x7fffffffffffffffULL; }\n"
    "static u64 __gt_f32_abs(u64 v) { return v & 0x7fffffffULL; }\n"
    "static u64 __gt_f64_min(u64 a, u64 b) { gt_f64 x, y; x.u = a; y.u = b; return x.d < y.d ? a : b; }\n"
    "static u64 __gt_f64_max(u64 a, u64 b) { gt_f64 x, y; x.u = a; y.u = b; return x.d > y.d ? a : b; }\n"
    "static u64 __gt_f32_min(u64 a, u64 b) { gt_f32 x, y; x.u = (u32)a; y.u = (u32)b; return x.f < y.f ? a : b; }\n"
    "static u64 __gt_f32_max(u64 a, u64 b) { gt_f32 x, y; x.u = (u32)a; y.u = (u32)b; return x.f > y.f ? a : b; }\n"
    "static int gt_strn(const char *s) { int n = 0; while (s[n]) n++; return n; }\n"
    "static u64 __gt_substr(u64 p, u64 start, u64 len) {\n"
    "    const char *s = (const char *)p; int n = gt_strn(s), st = (int)start, l = (int)len, i; char *o; u64 q;\n"
    "    if (st < 0) st += n; if (st < 0) st = 0; if (st > n) st = n;\n"
    "    if (l < 0) l = 0; if (st + l > n) l = n - st;\n"
    "    q = gt_alloc((u64)l + 1); o = (char *)q;\n"
    "    for (i = 0; i < l; i++) o[i] = s[st + i];\n"
    "    o[l] = 0; return q;\n"
    "}\n"
    "static u64 __gt_find(u64 a, u64 b) {\n"
    "    const char *x = (const char *)a; const char *y = (const char *)b; int i, j, yn = gt_strn(y);\n"
    "    if (!yn) return 0;\n"
    "    for (i = 0; x[i]; i++) {\n"
    "        for (j = 0; j < yn; j++) { if (x[i + j] != y[j]) break; }\n"
    "        if (j == yn) return (u64)i;\n"
    "    }\n"
    "    return (u64)(i64)-1;\n"
    "}\n"
    "static u64 __gt_upper(u64 p) {\n"
    "    const char *s = (const char *)p; int n = gt_strn(s), i; char *o = (char *)gt_alloc((u64)n + 1);\n"
    "    for (i = 0; i < n; i++) o[i] = (s[i] >= 'a' && s[i] <= 'z') ? (char)(s[i] - 32) : s[i];\n"
    "    o[n] = 0; return (u64)o;\n"
    "}\n"
    "static u64 __gt_lower(u64 p) {\n"
    "    const char *s = (const char *)p; int n = gt_strn(s), i; char *o = (char *)gt_alloc((u64)n + 1);\n"
    "    for (i = 0; i < n; i++) o[i] = (s[i] >= 'A' && s[i] <= 'Z') ? (char)(s[i] + 32) : s[i];\n"
    "    o[n] = 0; return (u64)o;\n"
    "}\n"
    "static u64 __gt_trim(u64 p) {\n"
    "    const char *s = (const char *)p; int n = gt_strn(s), a = 0, b = n, i; char *o;\n"
    "    while (a < b && (s[a] == ' ' || s[a] == '\\t' || s[a] == '\\n' || s[a] == '\\r')) a++;\n"
    "    while (b > a && (s[b-1] == ' ' || s[b-1] == '\\t' || s[b-1] == '\\n' || s[b-1] == '\\r')) b--;\n"
    "    o = (char *)gt_alloc((u64)(b - a) + 1);\n"
    "    for (i = a; i < b; i++) o[i - a] = s[i];\n"
    "    o[b - a] = 0; return (u64)o;\n"
    "}\n"
    "static u64 __gt_repeat(u64 p, u64 times) {\n"
    "    const char *s = (const char *)p; int n = gt_strn(s), t = (int)times, i, k; char *o;\n"
    "    if (t < 0) t = 0;\n"
    "    o = (char *)gt_alloc((u64)n * (u64)t + 1);\n"
    "    for (i = 0; i < t; i++) for (k = 0; k < n; k++) o[i * n + k] = s[k];\n"
    "    o[n * t] = 0; return (u64)o;\n"
    "}\n"
    "static u64 __gt_replace(u64 sp, u64 fp, u64 tp) {\n"
    "    const char *s = (const char *)sp; const char *f = (const char *)fp; const char *t = (const char *)tp;\n"
    "    int n = gt_strn(s), fn = gt_strn(f), tn = gt_strn(t), i = 0, o = 0, matched;\n"
    "    char *buf; u64 q;\n"
    "    if (!fn) return sp;\n"
    "    buf = (char *)gt_alloc((u64)n * (u64)(tn > fn ? tn : fn) + 1);\n"
    "    while (i < n) {\n"
    "        matched = 0;\n"
    "        if (i + fn <= n) {\n"
    "            int j; matched = 1;\n"
    "            for (j = 0; j < fn; j++) if (s[i + j] != f[j]) { matched = 0; break; }\n"
    "        }\n"
    "        if (matched) { int j; for (j = 0; j < tn; j++) buf[o++] = t[j]; i += fn; }\n"
    "        else buf[o++] = s[i++];\n"
    "    }\n"
    "    buf[o] = 0; q = gt_alloc((u64)o + 1);\n"
    "    { int j; for (j = 0; j < o; j++) ((char *)q)[j] = buf[j]; ((char *)q)[o] = 0; }\n"
    "    return q;\n"
    "}\n"
    "static u64 __gt_pad(u64 sp, u64 wp, u64 fp, int left) {\n"
    "    const char *s = (const char *)sp; const char *f = (const char *)fp;\n"
    "    int n = gt_strn(s), w = (int)wp, fn = gt_strn(f), i, k, pad; char *o; u64 q;\n"
    "    if (fn < 1) { f = \" \"; fn = 1; }\n"
    "    if (w <= n) { q = gt_alloc((u64)n + 1); for (i = 0; i < n; i++) ((char *)q)[i] = s[i]; ((char *)q)[n] = 0; return q; }\n"
    "    pad = w - n;\n"
    "    q = gt_alloc((u64)w + 1); o = (char *)q;\n"
    "    if (left) {\n"
    "        for (i = 0; i < pad; i++) o[i] = f[i % fn];\n"
    "        for (k = 0; k < n; k++) o[pad + k] = s[k];\n"
    "    } else {\n"
    "        for (k = 0; k < n; k++) o[k] = s[k];\n"
    "        for (i = 0; i < pad; i++) o[n + i] = f[i % fn];\n"
    "    }\n"
    "    o[w] = 0; return q;\n"
    "}\n"
    "static u64 __gt_pad_left(u64 s, u64 w, u64 f) { return __gt_pad(s, w, f, 1); }\n"
    "static u64 __gt_pad_right(u64 s, u64 w, u64 f) { return __gt_pad(s, w, f, 0); }\n"
    "static u64 __gt_split(u64 sp, u64 sepp) {\n"
    "    const char *s = (const char *)sp; const char *sep = (const char *)sepp;\n"
    "    GtVec *r = gt_vnew(); int n = gt_strn(s), sn = gt_strn(sep), start = 0, i = 0;\n"
    "    if (sn == 0) { gt_vpush(r, sp); return (u64)r; }\n"
    "    while (i <= n) {\n"
    "        int matched = 0;\n"
    "        if (i + sn <= n) {\n"
    "            int j; matched = 1;\n"
    "            for (j = 0; j < sn; j++) if (s[i + j] != sep[j]) { matched = 0; break; }\n"
    "        }\n"
    "        if (matched) {\n"
    "            int len = i - start, k; char *o = (char *)gt_alloc((u64)len + 1);\n"
    "            for (k = 0; k < len; k++) o[k] = s[start + k];\n"
    "            o[len] = 0; gt_vpush(r, (u64)o);\n"
    "            i += sn; start = i;\n"
    "        } else i++;\n"
    "    }\n"
    "    {\n"
    "        int len = n - start, k; char *o = (char *)gt_alloc((u64)len + 1);\n"
    "        for (k = 0; k < len; k++) o[k] = s[start + k];\n"
    "        o[len] = 0; gt_vpush(r, (u64)o);\n"
    "    }\n"
    "    return (u64)r;\n"
    "}\n"
    "static u64 __gt_join(u64 h, u64 sepp) {\n"
    "    GtVec *v = (GtVec *)h; const char *sep = (const char *)sepp; int sn = gt_strn(sep);\n"
    "    int total = 0, i, k, o = 0; char *buf; u64 q;\n"
    "    if (!v) return (u64)gt_alloc(1);\n"
    "    for (i = 0; i < (int)v->n; i++) total += gt_strn((const char *)v->d[i]);\n"
    "    total += sn * ((int)v->n - 1 > 0 ? (int)v->n - 1 : 0);\n"
    "    buf = (char *)gt_alloc((u64)total + 1);\n"
    "    for (i = 0; i < (int)v->n; i++) {\n"
    "        const char *s = (const char *)v->d[i];\n"
    "        if (i) for (k = 0; k < sn; k++) buf[o++] = sep[k];\n"
    "        for (k = 0; s[k]; k++) buf[o++] = s[k];\n"
    "    }\n"
    "    buf[o] = 0; q = gt_alloc((u64)o + 1);\n"
    "    for (k = 0; k < o; k++) ((char *)q)[k] = buf[k];\n"
    "    ((char *)q)[o] = 0;\n"
    "    return q;\n"
    "}\n"
    "static u64 __gt_fmt_int(u64 v, u64 wp) {\n"
    "    char b[32]; int n = 0, w = (int)wp, i; i64 x = (i64)v; u64 u; int neg = 0; char *o;\n"
    "    if (x < 0) { neg = 1; u = (u64)(-(x + 1)) + 1; } else u = (u64)x;\n"
    "    do { b[n++] = (char)('0' + (int)(u % 10)); u /= 10; } while (u);\n"
    "    if (neg) b[n++] = '-';\n"
    "    if (w < n) w = n;\n"
    "    o = (char *)gt_alloc((u64)w + 1);\n"
    "    for (i = 0; i < w - n; i++) o[i] = ' ';\n"
    "    for (i = 0; i < n; i++) o[w - 1 - i] = b[i];\n"
    "    o[w] = 0; return (u64)o;\n"
    "}\n"
    "static u64 __gt_assert(u64 cond, u64 msg) {\n"
    "    if (!cond) { gt_ws(\"assert failed: \"); gt_ws((const char *)msg); gt_ws(\"\\n\"); gt_trap(); }\n"
    "    return 0;\n"
    "}\n"
    "\n"
    "/* ---------------- 数学（不依赖 libm） ---------------- */\n"
    "static double gt_sqrt(double x) { double r; int i; if (x <= 0.0) return 0.0; r = x;\n"
    "    for (i = 0; i < 60; i++) r = 0.5 * (r + x / r); return r; }\n"
    "static double gt_floor(double x) { i64 t = (i64)x; if ((double)t > x) t--; return (double)t; }\n"
    "static double gt_ceil(double x) { i64 t = (i64)x; if ((double)t < x) t++; return (double)t; }\n"
    "static double gt_round(double x) { return gt_floor(x + 0.5); }\n"
    "static double gt_trunc(double x) { i64 t = (i64)x; return (double)t; }\n"
    "static double gt_exp(double x) { double s = 1.0, t = 1.0; int i;\n"
    "    for (i = 1; i < 60; i++) { t *= x / (double)i; s += t; } return s; }\n"
    "static double gt_log(double x) { double y, y2, s, t; int i, k = 0;\n"
    "    if (x <= 0.0) return 0.0;\n"
    "    while (x >= 2.0) { x *= 0.5; k++; }\n"
    "    while (x < 1.0) { x *= 2.0; k--; }\n"
    "    y = (x - 1.0) / (x + 1.0); y2 = y * y; s = 0.0; t = y;\n"
    "    for (i = 1; i < 40; i += 2) { s += t / (double)i; t *= y2; }\n"
    "    return 2.0 * s + (double)k * 0.69314718055994530942; }\n"
    "static double gt_sin(double x) { double s = x, t = x; int i;\n"
    "    for (i = 1; i < 25; i++) { t *= -x * x / (double)((2 * i) * (2 * i + 1)); s += t; } return s; }\n"
    "static double gt_cos(double x) { double s = 1.0, t = 1.0; int i;\n"
    "    for (i = 1; i < 25; i++) { t *= -x * x / (double)((2 * i - 1) * (2 * i)); s += t; } return s; }\n"
    "static double gt_pow(double b, double e) {\n"
    "    i64 n = (i64)e; double r = 1.0; i64 k, i;\n"
    "    if (e == (double)n && n > -4096 && n < 4096) {\n"
    "        k = n < 0 ? -n : n;\n"
    "        for (i = 0; i < k; i++) r *= b;\n"
    "        return n < 0 ? 1.0 / r : r;\n"
    "    }\n"
    "    if (b <= 0.0) return 0.0;\n"
    "    return gt_exp(e * gt_log(b));\n"
    "}\n"
    "static u64 __gt_sqrt(u64 v) { gt_f64 a; a.u = v; a.d = gt_sqrt(a.d); return a.u; }\n"
    "static u64 __gt_floor(u64 v) { gt_f64 a; a.u = v; a.d = gt_floor(a.d); return a.u; }\n"
    "static u64 __gt_ceil(u64 v) { gt_f64 a; a.u = v; a.d = gt_ceil(a.d); return a.u; }\n"
    "static u64 __gt_round(u64 v) { gt_f64 a; a.u = v; a.d = gt_round(a.d); return a.u; }\n"
    "static u64 __gt_trunc(u64 v) { gt_f64 a; a.u = v; a.d = gt_trunc(a.d); return a.u; }\n"
    "static u64 __gt_sin(u64 v) { gt_f64 a; a.u = v; a.d = gt_sin(a.d); return a.u; }\n"
    "static u64 __gt_cos(u64 v) { gt_f64 a; a.u = v; a.d = gt_cos(a.d); return a.u; }\n"
    "static u64 __gt_tan(u64 v) { gt_f64 a; a.u = v; a.d = gt_sin(a.d) / gt_cos(a.d); return a.u; }\n"
    "static u64 __gt_exp(u64 v) { gt_f64 a; a.u = v; a.d = gt_exp(a.d); return a.u; }\n"
    "static u64 __gt_log(u64 v) { gt_f64 a; a.u = v; a.d = gt_log(a.d); return a.u; }\n"
    "static u64 __gt_pow(u64 a, u64 b) { gt_f64 x, y; x.u = a; y.u = b; x.d = gt_pow(x.d, y.d); return x.u; }\n"
    "static u64 __gt_pi(void) { gt_f64 a; a.d = 3.14159265358979323846; return a.u; }\n"
    "static u64 __gt_e(void) { gt_f64 a; a.d = 2.71828182845904523536; return a.u; }\n"
    "static double gt_atan(double x) {\n"
    "    int neg = 0, inv = 0, i; double s, t, x2, pi2 = 1.57079632679489661923;\n"
    "    if (x < 0.0) { neg = 1; x = -x; }\n"
    "    if (x > 1.0) { inv = 1; x = 1.0 / x; }\n"
    "    if (x > 0.5) {\n"
    "        double y = (x - 1.0) / (x + 1.0);\n"
    "        s = y; t = y; x2 = y * y;\n"
    "        for (i = 1; i < 60; i++) { t *= -x2; s += t / (double)(2 * i + 1); }\n"
    "        s += 0.78539816339744830962;\n"
    "    } else {\n"
    "        s = x; t = x; x2 = x * x;\n"
    "        for (i = 1; i < 80; i++) { t *= -x2; s += t / (double)(2 * i + 1); }\n"
    "    }\n"
    "    if (inv) s = pi2 - s;\n"
    "    return neg ? -s : s;\n"
    "}\n"
    "static double gt_atan2(double y, double x) {\n"
    "    double pi = 3.14159265358979323846, pi2 = 1.57079632679489661923;\n"
    "    if (x > 0.0) return gt_atan(y / x);\n"
    "    if (x < 0.0) return y >= 0.0 ? gt_atan(y / x) + pi : gt_atan(y / x) - pi;\n"
    "    if (y > 0.0) return pi2;\n"
    "    if (y < 0.0) return -pi2;\n"
    "    return 0.0;\n"
    "}\n"
    "static double gt_asin(double x) {\n"
    "    if (x <= -1.0) return -1.57079632679489661923;\n"
    "    if (x >= 1.0) return 1.57079632679489661923;\n"
    "    return gt_atan(x / gt_sqrt(1.0 - x * x));\n"
    "}\n"
    "static double gt_acos(double x) { return 1.57079632679489661923 - gt_asin(x); }\n"
    "static double gt_fmod(double x, double y) { double q; if (y == 0.0) return 0.0; q = gt_trunc(x / y); return x - q * y; }\n"
    "static double gt_hypot(double x, double y) { return gt_sqrt(x * x + y * y); }\n"
    "static double gt_cbrt(double x) {\n"
    "    double r; int i; int neg = 0;\n"
    "    if (x == 0.0) return 0.0;\n"
    "    if (x < 0.0) { neg = 1; x = -x; }\n"
    "    r = x > 1.0 ? x / 3.0 + 1.0 : x;\n"
    "    for (i = 0; i < 40; i++) r = (2.0 * r + x / (r * r)) / 3.0;\n"
    "    return neg ? -r : r;\n"
    "}\n"
    "static u64 __gt_asin(u64 v) { gt_f64 a; a.u = v; a.d = gt_asin(a.d); return a.u; }\n"
    "static u64 __gt_acos(u64 v) { gt_f64 a; a.u = v; a.d = gt_acos(a.d); return a.u; }\n"
    "static u64 __gt_atan(u64 v) { gt_f64 a; a.u = v; a.d = gt_atan(a.d); return a.u; }\n"
    "static u64 __gt_atan2(u64 a, u64 b) { gt_f64 x, y; x.u = a; y.u = b; x.d = gt_atan2(x.d, y.d); return x.u; }\n"
    "static u64 __gt_log2(u64 v) { gt_f64 a; a.u = v; a.d = gt_log(a.d) / 0.69314718055994530942; return a.u; }\n"
    "static u64 __gt_log10(u64 v) { gt_f64 a; a.u = v; a.d = gt_log(a.d) / 2.30258509299404568402; return a.u; }\n"
    "static u64 __gt_fmod(u64 a, u64 b) { gt_f64 x, y; x.u = a; y.u = b; x.d = gt_fmod(x.d, y.d); return x.u; }\n"
    "static u64 __gt_hypot(u64 a, u64 b) { gt_f64 x, y; x.u = a; y.u = b; x.d = gt_hypot(x.d, y.d); return x.u; }\n"
    "static u64 __gt_cbrt(u64 v) { gt_f64 a; a.u = v; a.d = gt_cbrt(a.d); return a.u; }\n"
    "\n"
    "/* ---------------- 整数数学 ---------------- */\n"
    "static u64 __gt_gcd(u64 a, u64 b) {\n"
    "    i64 x = (i64)a, y = (i64)b, t;\n"
    "    if (x < 0) x = -x; if (y < 0) y = -y;\n"
    "    while (y) { t = x % y; x = y; y = t; }\n"
    "    return (u64)x;\n"
    "}\n"
    "static u64 __gt_lcm(u64 a, u64 b) {\n"
    "    i64 g = (i64)__gt_gcd(a, b), x = (i64)a, y = (i64)b;\n"
    "    if (!g) return 0;\n"
    "    if (x < 0) x = -x; if (y < 0) y = -y;\n"
    "    return (u64)(x / g * y);\n"
    "}\n"
    "static u64 __gt_ipow(u64 b, u64 e) {\n"
    "    i64 base = (i64)b, n = (i64)e, r = 1, k;\n"
    "    if (n < 0) return 0;\n"
    "    for (k = 0; k < n; k++) r *= base;\n"
    "    return (u64)r;\n"
    "}\n"
    "static u64 __gt_isqrt(u64 v) {\n"
    "    u64 x, y;\n"
    "    if (v == 0) return 0;\n"
    "    x = v; y = (x + 1) / 2;\n"
    "    while (y < x) { x = y; y = (x + v / x) / 2; }\n"
    "    return x;\n"
    "}\n"
    "static u64 gt_mulmod(u64 a, u64 b, u64 m) {\n"
    "    u64 r = 0;\n"
    "    if (!m) return 0;\n"
    "    a %= m;\n"
    "    while (b) { if (b & 1ULL) { r += a; if (r >= m) r -= m; } a += a; if (a >= m) a -= m; b >>= 1; }\n"
    "    return r;\n"
    "}\n"
    "static u64 __gt_powmod(u64 b, u64 e, u64 m) {\n"
    "    u64 r = 1, base = m ? b % m : b;\n"
    "    if (!m) return 0;\n"
    "    while (e) { if (e & 1ULL) r = gt_mulmod(r, base, m); base = gt_mulmod(base, base, m); e >>= 1; }\n"
    "    return r;\n"
    "}\n"
    "static u64 __gt_factorial(u64 n) {\n"
    "    i64 k, r = 1; if ((i64)n < 0) return 0;\n"
    "    for (k = 2; k <= (i64)n; k++) r *= k;\n"
    "    return (u64)r;\n"
    "}\n"
    "static u64 __gt_fib(u64 n) {\n"
    "    i64 a = 0, b = 1, k, t; if ((i64)n < 0) return 0;\n"
    "    for (k = 0; k < (i64)n; k++) { t = a + b; a = b; b = t; }\n"
    "    return (u64)a;\n"
    "}\n"
    "static u64 __gt_isprime(u64 nv) {\n"
    "    i64 n = (i64)nv, d;\n"
    "    if (n < 2) return 0;\n"
    "    if (n % 2 == 0) return n == 2;\n"
    "    for (d = 3; d * d <= n; d += 2) if (n % d == 0) return 0;\n"
    "    return 1;\n"
    "}\n"
    "static u64 __gt_comb(u64 nv, u64 kv) {\n"
    "    i64 n = (i64)nv, k = (i64)kv, i, r = 1;\n"
    "    if (k < 0 || n < 0 || k > n) return 0;\n"
    "    if (k > n - k) k = n - k;\n"
    "    for (i = 1; i <= k; i++) r = r * (n - k + i) / i;\n"
    "    return (u64)r;\n"
    "}\n"
    "\n"
    "/* ---------------- 字符串扩展 ---------------- */\n"
    "static u64 __gt_utf8_len(u64 p) {\n"
    "    const char *s = (const char *)p; u64 n = 0, i = 0;\n"
    "    if (!s) return 0;\n"
    "    while (s[i]) { unsigned char c = (unsigned char)s[i]; if ((c & 0xC0) != 0x80) n++; i++; }\n"
    "    return n;\n"
    "}\n"
    "static u64 __gt_startswith(u64 a, u64 b) {\n"
    "    const char *x = (const char *)a; const char *y = (const char *)b; u64 i = 0;\n"
    "    if (!x || !y) return 0;\n"
    "    while (y[i]) { if (x[i] != y[i]) return 0; i++; }\n"
    "    return 1;\n"
    "}\n"
    "static u64 __gt_endswith(u64 a, u64 b) {\n"
    "    const char *x = (const char *)a; const char *y = (const char *)b; u64 lx = 0, ly = 0, i;\n"
    "    if (!x || !y) return 0;\n"
    "    while (x[lx]) lx++; while (y[ly]) ly++;\n"
    "    if (ly > lx) return 0;\n"
    "    for (i = 0; i < ly; i++) if (x[lx - ly + i] != y[i]) return 0;\n"
    "    return 1;\n"
    "}\n"
    "static u64 __gt_str_count(u64 a, u64 b) {\n"
    "    const char *x = (const char *)a; const char *y = (const char *)b;\n"
    "    u64 lx = 0, ly = 0, i, j, c = 0;\n"
    "    if (!x || !y) return 0;\n"
    "    while (x[lx]) lx++; while (y[ly]) ly++;\n"
    "    if (!ly) return 0;\n"
    "    for (i = 0; i + ly <= lx; i++) { for (j = 0; j < ly; j++) if (x[i + j] != y[j]) break; if (j == ly) { c++; i += ly - 1; } }\n"
    "    return c;\n"
    "}\n"
    "static u64 __gt_reverse(u64 p) {\n"
    "    const char *s = (const char *)p; u64 n = 0, i; char *o; u64 q;\n"
    "    if (!s) return (u64)gt_alloc(1);\n"
    "    while (s[n]) n++;\n"
    "    q = gt_alloc(n + 1); o = (char *)q;\n"
    "    for (i = 0; i < n; i++) o[i] = s[n - 1 - i];\n"
    "    o[n] = 0; return q;\n"
    "}\n"
    "static u64 __gt_capitalize(u64 p) {\n"
    "    const char *s = (const char *)p; u64 n = 0, i; char *o; u64 q; unsigned char c;\n"
    "    if (!s) return (u64)gt_alloc(1);\n"
    "    while (s[n]) n++;\n"
    "    q = gt_alloc(n + 1); o = (char *)q;\n"
    "    for (i = 0; i < n; i++) {\n"
    "        c = (unsigned char)s[i];\n"
    "        if (i == 0) { if (c >= 'a' && c <= 'z') c = (unsigned char)(c - 32); }\n"
    "        else if (c >= 'A' && c <= 'Z') c = (unsigned char)(c + 32);\n"
    "        o[i] = (char)c;\n"
    "    }\n"
    "    o[n] = 0; return q;\n"
    "}\n"
    "static u64 __gt_isnumeric(u64 p) {\n"
    "    const char *s = (const char *)p; int any = 0, dot = 0;\n"
    "    if (!s) return 0;\n"
    "    while (*s == ' ' || *s == '\\t') s++;\n"
    "    if (*s == '-' || *s == '+') s++;\n"
    "    while (*s) {\n"
    "        if (*s >= '0' && *s <= '9') any = 1;\n"
    "        else if (*s == '.' && !dot) dot = 1;\n"
    "        else if (*s == ' ' || *s == '\\t' || *s == '\\n' || *s == '\\r') { s++; break; }\n"
    "        else return 0;\n"
    "        s++;\n"
    "    }\n"
    "    while (*s == ' ' || *s == '\\t' || *s == '\\n' || *s == '\\r') s++;\n"
    "    return (u64)(any && *s == 0);\n"
    "}\n"
    "static u64 gt_pad_str(u64 p, u64 wv, int left, int zero) {\n"
    "    const char *s = (const char *)p; u64 n = 0, i, w = wv; char *o; u64 q;\n"
    "    if (!s) s = \"\";\n"
    "    while (s[n]) n++;\n"
    "    if (w < n) w = n;\n"
    "    q = gt_alloc(w + 1); o = (char *)q;\n"
    "    for (i = 0; i < w; i++) o[i] = zero ? '0' : ' ';\n"
    "    if (left) for (i = 0; i < n; i++) o[i] = s[i];\n"
    "    else for (i = 0; i < n; i++) o[w - n + i] = s[i];\n"
    "    o[w] = 0; return q;\n"
    "}\n"
    "static u64 __gt_ljust(u64 p, u64 w) { return gt_pad_str(p, w, 1, 0); }\n"
    "static u64 __gt_rjust(u64 p, u64 w) { return gt_pad_str(p, w, 0, 0); }\n"
    "static u64 __gt_zfill(u64 p, u64 w) { return gt_pad_str(p, w, 0, 1); }\n"
    "static u64 __gt_center(u64 p, u64 wv) {\n"
    "    const char *s = (const char *)p; u64 n = 0, w = wv, left, i, total; char *o; u64 q;\n"
    "    if (!s) s = \"\";\n"
    "    while (s[n]) n++;\n"
    "    if (w < n) w = n;\n"
    "    total = w - n; left = total / 2;\n"
    "    q = gt_alloc(w + 1); o = (char *)q;\n"
    "    for (i = 0; i < w; i++) o[i] = ' ';\n"
    "    for (i = 0; i < n; i++) o[left + i] = s[i];\n"
    "    o[w] = 0; return q;\n"
    "}\n"
    "\n"
    "/* ---------------- 裸内存 ---------------- */\n"
    "static u64 __gt_mem_alloc(u64 n) { return gt_alloc(n); }\n"
    "static u64 __gt_mem_store_i64(u64 p, u64 off, u64 v) { *(u64 *)(p + off) = v; return 0; }\n"
    "static u64 __gt_mem_load_i64(u64 p, u64 off) { return *(u64 *)(p + off); }\n"
    "static u64 __gt_mem_store_u8(u64 p, u64 off, u64 v) { *(unsigned char *)(p + off) = (unsigned char)v; return 0; }\n"
    "static u64 __gt_mem_load_u8(u64 p, u64 off) { return (u64)*(unsigned char *)(p + off); }\n"
    "static u64 __gt_mem_copy(u64 d, u64 s, u64 n) {\n"
    "    unsigned char *a = (unsigned char *)d; const unsigned char *b = (const unsigned char *)s; u64 i;\n"
    "    for (i = 0; i < n; i++) a[i] = b[i];\n"
    "    return 0;\n"
    "}\n"
    "static u64 __gt_mem_set(u64 p, u64 off, u64 v) { *(unsigned char *)(p + off) = (unsigned char)v; return 0; }\n"
    "\n"
    "/* ---------------- 字符串构建器 ---------------- */\n"
    "typedef struct { char *d; u64 n; u64 cap; } GtSb;\n"
    "static void gt_sbgrow(GtSb *b, u64 need) {\n"
    "    u64 nc, i; char *nd;\n"
    "    if (b->n + need <= b->cap) return;\n"
    "    nc = b->cap ? b->cap * 2 : 64;\n"
    "    while (nc < b->n + need) nc *= 2;\n"
    "    nd = (char *)gt_alloc(nc);\n"
    "    for (i = 0; i < b->n; i++) nd[i] = b->d[i];\n"
    "    b->d = nd; b->cap = nc;\n"
    "}\n"
    "static u64 __gt_sb_new(void) {\n"
    "    GtSb *b = (GtSb *)gt_alloc(sizeof(GtSb));\n"
    "    b->d = (char *)0; b->n = 0; b->cap = 0;\n"
    "    return (u64)b;\n"
    "}\n"
    "static u64 __gt_sb_push_str(u64 h, u64 p) {\n"
    "    GtSb *b = (GtSb *)h; const char *s = (const char *)p; u64 i = 0, k;\n"
    "    if (!b || !s) return 0;\n"
    "    while (s[i]) i++;\n"
    "    gt_sbgrow(b, i);\n"
    "    for (k = 0; k < i; k++) b->d[b->n + k] = s[k];\n"
    "    b->n += i;\n"
    "    return 0;\n"
    "}\n"
    "static u64 __gt_sb_push_int(u64 h, u64 v) { return __gt_sb_push_str(h, __gt_int_str(v)); }\n"
    "static u64 __gt_sb_push_f64(u64 h, u64 v) { return __gt_sb_push_str(h, __gt_f64_str(v)); }\n"
    "static u64 __gt_sb_push_bool(u64 h, u64 v) { return __gt_sb_push_str(h, __gt_bool_str(v)); }\n"
    "static u64 __gt_sb_push_char(u64 h, u64 c) {\n"
    "    GtSb *b = (GtSb *)h;\n"
    "    if (!b) return 0;\n"
    "    gt_sbgrow(b, 1);\n"
    "    b->d[b->n++] = (char)c;\n"
    "    return 0;\n"
    "}\n"
    "static u64 __gt_sb_pop(u64 h) { GtSb *b = (GtSb *)h; if (b && b->n) b->n--; return 0; }\n"
    "static u64 __gt_sb_finish(u64 h) {\n"
    "    GtSb *b = (GtSb *)h; char *o; u64 i, q;\n"
    "    if (!b) return (u64)gt_alloc(1);\n"
    "    q = gt_alloc(b->n + 1); o = (char *)q;\n"
    "    for (i = 0; i < b->n; i++) o[i] = b->d[i];\n"
    "    o[b->n] = 0;\n"
    "    return q;\n"
    "}\n"
    "\n"
    "/* ---------------- 通道批量操作 ---------------- */\n"
    "static u64 __gt_chan_send_batch(u64 ch, u64 lp) {\n"
    "    GtVec *v = (GtVec *)lp; u64 i;\n"
    "    if (!ch || !v) return 0;\n"
    "    for (i = 0; i < v->n; i++) __gt_list_push(ch, v->d[i]);\n"
    "    return v->n;\n"
    "}\n"
    "static u64 __gt_chan_recv_batch(u64 ch, u64 nv) {\n"
    "    GtVec *v = (GtVec *)ch, *r = gt_vnew(); u64 i, n = nv;\n"
    "    if (!v) return (u64)r;\n"
    "    for (i = 0; i < n && v->n > 0; i++) {\n"
    "        u64 j; gt_vpush(r, v->d[0]);\n"
    "        for (j = 0; j + 1 < v->n; j++) v->d[j] = v->d[j + 1];\n"
    "        v->n--;\n"
    "    }\n"
    "    return (u64)r;\n"
    "}\n"
    "\n"
    "/* ---------------- 十进制（定点 i64 尾数 + 十进制位数） ---------------- */\n"    "typedef struct { i64 mant; i64 scale; } GtDec;\n"
    "static i64 gt_p10(int n) { i64 r = 1; while (n-- > 0) r *= 10; return r; }\n"
    "static GtDec *gt_decnew(void) {\n"
    "    GtDec *d = (GtDec *)gt_alloc(sizeof(GtDec));\n"
    "    d->mant = 0; d->scale = 0;\n"
    "    return d;\n"
    "}\n"
    "static void gt_dec_norm(GtDec *d) {\n"
    "    while (d->scale > 0 && d->mant != 0 && d->mant % 10 == 0) { d->mant /= 10; d->scale--; }\n"
    "}\n"
    "static u64 __gt_dec_parse(u64 p) {\n"
    "    const char *s = (const char *)p; GtDec *d = gt_decnew(); int neg = 0, any = 0, e = 0, esign = 1;\n"
    "    if (!s) return (u64)d;\n"
    "    while (*s == ' ' || *s == '\\t') s++;\n"
    "    if (*s == '-') { neg = 1; s++; } else if (*s == '+') s++;\n"
    "    while (*s >= '0' && *s <= '9') { d->mant = d->mant * 10 + (*s - '0'); s++; any = 1; }\n"
    "    if (*s == '.') {\n"
    "        s++;\n"
    "        while (*s >= '0' && *s <= '9') { d->mant = d->mant * 10 + (*s - '0'); d->scale++; s++; any = 1; }\n"
    "    }\n"
    "    if (any && (*s == 'e' || *s == 'E')) {\n"
    "        int ea = 0; s++;\n"
    "        if (*s == '-') { esign = -1; s++; } else if (*s == '+') s++;\n"
    "        while (*s >= '0' && *s <= '9') { e = e * 10 + (*s - '0'); s++; ea = 1; }\n"
    "        if (!ea) e = 0;\n"
    "        if (esign > 0) { while (e-- > 0) d->mant *= 10; }\n"
    "        else { while (e-- > 0) { d->scale++; } }\n"
    "    }\n"
    "    if (neg) d->mant = -d->mant;\n"
    "    gt_dec_norm(d);\n"
    "    return (u64)d;\n"
    "}\n"
    "static u64 __gt_dec_from_int(u64 v) {\n"
    "    GtDec *d = gt_decnew(); d->mant = (i64)v; d->scale = 0; return (u64)d;\n"
    "}\n"
    "static u64 __gt_dec_from_f64(u64 v) {\n"
    "    gt_f64 x; char b[80]; int n, i, k = 0; char t[96];\n"
    "    x.u = v; n = gt_fmt(x.d, b);\n"
    "    for (i = 0; i < n && k < 90; i++) t[k++] = b[i];\n"
    "    t[k] = 0;\n"
    "    return __gt_dec_parse((u64)t);\n"
    "}\n"
    "static u64 gt_dec_aligned(u64 ap, u64 bp, i64 *am, i64 *as_, i64 *bm, i64 *bs) {\n"
    "    GtDec *a = (GtDec *)ap, *b = (GtDec *)bp;\n"
    "    if (!a || !b) return 0;\n"
    "    *am = a->mant; *as_ = a->scale; *bm = b->mant; *bs = b->scale;\n"
    "    while (*as_ < *bs) { *am *= 10; (*as_)++; }\n"
    "    while (*bs < *as_) { *bm *= 10; (*bs)++; }\n"
    "    return 1;\n"
    "}\n"
    "static u64 __gt_dec_add(u64 ap, u64 bp) {\n"
    "    i64 am, as_, bm, bs; GtDec *r;\n"
    "    if (!gt_dec_aligned(ap, bp, &am, &as_, &bm, &bs)) return 0;\n"
    "    r = gt_decnew(); r->mant = am + bm; r->scale = as_;\n"
    "    gt_dec_norm(r);\n"
    "    return (u64)r;\n"
    "}\n"
    "static u64 __gt_dec_sub(u64 ap, u64 bp) {\n"
    "    i64 am, as_, bm, bs; GtDec *r;\n"
    "    if (!gt_dec_aligned(ap, bp, &am, &as_, &bm, &bs)) return 0;\n"
    "    r = gt_decnew(); r->mant = am - bm; r->scale = as_;\n"
    "    gt_dec_norm(r);\n"
    "    return (u64)r;\n"
    "}\n"
    "static u64 __gt_dec_mul(u64 ap, u64 bp) {\n"
    "    GtDec *a = (GtDec *)ap, *b = (GtDec *)bp, *r;\n"
    "    if (!a || !b) return 0;\n"
    "    r = gt_decnew(); r->mant = a->mant * b->mant; r->scale = a->scale + b->scale;\n"
    "    gt_dec_norm(r);\n"
    "    return (u64)r;\n"
    "}\n"
    "static u64 __gt_dec_div(u64 ap, u64 bp) {\n"
    "    i64 am, as_, bm, bs; GtDec *r;\n"
    "    if (!gt_dec_aligned(ap, bp, &am, &as_, &bm, &bs) || bm == 0) return (u64)gt_decnew();\n"
    "    r = gt_decnew();\n"
    "    r->mant = (am * 1000000) / bm; r->scale = as_ + 6;\n"
    "    gt_dec_norm(r);\n"
    "    return (u64)r;\n"
    "}\n"
    "static u64 __gt_dec_rem(u64 ap, u64 bp) {\n"
    "    i64 am, as_, bm, bs; GtDec *r;\n"
    "    if (!gt_dec_aligned(ap, bp, &am, &as_, &bm, &bs) || bm == 0) return (u64)gt_decnew();\n"
    "    r = gt_decnew(); r->mant = am % bm; r->scale = as_;\n"
    "    gt_dec_norm(r);\n"
    "    return (u64)r;\n"
    "}\n"
    "static u64 __gt_dec_neg(u64 ap) {\n"
    "    GtDec *a = (GtDec *)ap, *r;\n"
    "    if (!a) return 0;\n"
    "    r = gt_decnew(); r->mant = -a->mant; r->scale = a->scale;\n"
    "    return (u64)r;\n"
    "}\n"
    "static i64 __gt_dec_cmp(u64 ap, u64 bp) {\n"
    "    i64 am, as_, bm, bs;\n"
    "    if (!gt_dec_aligned(ap, bp, &am, &as_, &bm, &bs)) return 0;\n"
    "    if (am < bm) return -1;\n"
    "    if (am > bm) return 1;\n"
    "    return 0;\n"
    "}\n"
    "static u64 __gt_dec_i(u64 ap) {\n"
    "    GtDec *a = (GtDec *)ap; i64 p;\n"
    "    if (!a) return 0;\n"
    "    p = gt_p10((int)a->scale);\n"
    "    return (u64)(a->mant / p);\n"
    "}\n"
    "static u64 __gt_dec_f64(u64 ap) {\n"
    "    GtDec *a = (GtDec *)ap; gt_f64 r; double v = 0.0, sc = 1.0; i64 p, m; int i;\n"
    "    if (!a) { r.d = 0.0; return r.u; }\n"
    "    p = gt_p10((int)a->scale);\n"
    "    m = a->mant;\n"
    "    r.d = (double)(m / p);\n"
    "    m = m % p; if (m < 0) m = -m;\n"
    "    for (i = 0; i < (int)a->scale; i++) { sc *= 0.1; v += (double)(m % 10) * sc; m /= 10; }\n"
    "    r.d += v;\n"
    "    if (a->mant < 0) r.d = -r.d;\n"
    "    return r.u;\n"
    "}\n"
    "static u64 __gt_dec_str(u64 ap) {\n"
    "    GtDec *a = (GtDec *)ap; i64 p, ip, fp, t; char b[48]; int n = 0, i, fn = 0; char fb[32];\n"
    "    char *o; u64 q; int neg = 0; int fs = 0;\n"
    "    if (!a) return (u64)gt_alloc(1);\n"
    "    p = gt_p10((int)a->scale);\n"
    "    ip = a->mant / p; fp = a->mant % p;\n"
    "    if (fp < 0) fp = -fp;\n"
    "    if (a->mant < 0) neg = 1;\n"
    "    if (ip < 0) ip = -ip;\n"
    "    do { b[n++] = (char)('0' + (int)(ip % 10)); ip /= 10; } while (ip);\n"
    "    fs = (int)a->scale;\n"
    "    if (fp == 0) fs = 0;\n"
    "    else {\n"
    "        t = fp;\n"
    "        while (fs > 0) { fb[fn++] = (char)('0' + (int)(t % 10)); t /= 10; fs--; }\n"
    "        while (fn > 0 && fb[fn - 1] == '0') fn--;\n"
    "    }\n"
    "    q = gt_alloc((u64)(n + fn + 2)); o = (char *)q;\n"
    "    {\n"
    "        int k = 0;\n"
    "        if (neg) o[k++] = '-';\n"
    "        for (i = n - 1; i >= 0; i--) o[k++] = b[i];\n"
    "        if (fn > 0) { o[k++] = '.'; for (i = fn - 1; i >= 0; i--) o[k++] = fb[i]; }\n"
    "        o[k] = 0;\n"
    "    }\n"
    "    return q;\n"
    "}\n"
    "static u64 __gt_putdec(u64 ap) { gt_ws((const char *)__gt_dec_str(ap)); return 0; }\n"
    "\n"
    "/* ---------------- 随机数 / 熵 / core ---------------- */\n"
    "static u64 gt_rng_state = 88172645463325252ULL;\n"
    "static u64 gt_rng_next(void) {\n"
    "    u64 x = gt_rng_state; x ^= x << 13; x ^= x >> 7; x ^= x << 17; gt_rng_state = x; return x;\n"
    "}\n"
    "static u64 __gt_seed(u64 v) { gt_rng_state = v ? v : 88172645463325252ULL; return 0; }\n"
    "static u64 gt_rng_f64(void) { gt_f64 r; u64 x = gt_rng_next() >> 11; r.d = (double)x / 9007199254740992.0; return r.u; }\n"
    "static u64 __gt_random(void) { return gt_rng_f64(); }\n"
    "static u64 __gt_randint(u64 a, u64 b) {\n"
    "    i64 lo = (i64)a, hi = (i64)b;\n"
    "    if (hi < lo) return a;\n"
    "    return (u64)(lo + (i64)(gt_rng_next() % (u64)(hi - lo + 1)));\n"
    "}\n"
    "static u64 __gt_randrange(u64 a, u64 b) {\n"
    "    i64 lo = (i64)a, hi = (i64)b;\n"
    "    if (hi <= lo) return a;\n"
    "    return (u64)(lo + (i64)(gt_rng_next() % (u64)(hi - lo)));\n"
    "}\n"
    "static u64 __gt_uniform(u64 a, u64 b) {\n"
    "    gt_f64 x, y, t, r;\n"
    "    x.u = a; y.u = b; t.u = gt_rng_f64();\n"
    "    r.d = x.d + (y.d - x.d) * t.d;\n"
    "    return r.u;\n"
    "}\n"
    "static u64 __gt_count_items(u64 p) {\n"
    "    const char *s = (const char *)p; u64 n = 1, i = 0;\n"
    "    if (!s || !s[0]) return 0;\n"
    "    while (s[i]) { if (s[i] == '\\n') n++; i++; }\n"
    "    return n;\n"
    "}\n"
    "static u64 __gt_item_at(u64 p, u64 idx) {\n"
    "    const char *s = (const char *)p; u64 k = 0, i = 0, start = 0, len; u64 q; char *o;\n"
    "    if (!s) return (u64)gt_alloc(1);\n"
    "    while (s[i]) {\n"
    "        if (s[i] == '\\n') { if (k == idx) break; k++; start = i + 1; }\n"
    "        i++;\n"
    "    }\n"
    "    len = i - start;\n"
    "    q = gt_alloc(len + 1); o = (char *)q;\n"
    "    { u64 j; for (j = 0; j < len; j++) o[j] = s[start + j]; }\n"
    "    o[len] = 0;\n"
    "    return q;\n"
    "}\n"
    "static u64 __gt_choice(u64 p) {\n"
    "    u64 n = __gt_count_items(p);\n"
    "    if (!n) return (u64)gt_alloc(1);\n"
    "    return __gt_item_at(p, gt_rng_next() % n);\n"
    "}\n"
    "static u64 __gt_shuffle(u64 p) {\n"
    "    u64 n = __gt_count_items(p), i; GtVec *v = gt_vnew(); u64 q;\n"
    "    for (i = 0; i < n; i++) gt_vpush(v, __gt_item_at(p, i));\n"
    "    for (i = n; i > 1; i--) { u64 j = gt_rng_next() % i, t; t = v->d[i - 1]; v->d[i - 1] = v->d[j]; v->d[j] = t; }\n"
    "    q = __gt_join((u64)v, (u64)\"\\n\");\n"
    "    return q;\n"
    "}\n"
    "static u64 __gt_sample(u64 p, u64 k) {\n"
    "    u64 n = __gt_count_items(p), i; GtVec *v = gt_vnew(); u64 sh, q = 0;\n"
    "    for (i = 0; i < n; i++) gt_vpush(v, __gt_item_at(p, i));\n"
    "    for (i = n; i > 1; i--) { u64 j = gt_rng_next() % i, t; t = v->d[i - 1]; v->d[i - 1] = v->d[j]; v->d[j] = t; }\n"
    "    if (k < v->n) v->n = k;\n"
    "    sh = __gt_join((u64)v, (u64)\"\\n\");\n"
    "    q = sh;\n"
    "    return q;\n"
    "}\n"
    "static u64 __gt_gauss(u64 a, u64 b) {\n"
    "    gt_f64 mu, sg, r; int i; double s = 0.0;\n"
    "    mu.u = a; sg.u = b;\n"
    "    for (i = 0; i < 12; i++) { gt_f64 t; t.u = gt_rng_f64(); s += t.d; }\n"
    "    r.d = mu.d + (s - 6.0) * sg.d;\n"
    "    return r.u;\n"
    "}\n"
    "static u64 __gt_entropy_hex(u64 nv) {\n"
    "    static const char *hx = \"0123456789abcdef\";\n"
    "    u64 n = nv, i, q; char *o;\n"
    "    if (n > 4096) n = 4096;\n"
    "    q = gt_alloc(n * 2 + 1); o = (char *)q;\n"
    "    for (i = 0; i < n; i++) { unsigned char b = (unsigned char)(gt_rng_next() & 255); o[i * 2] = hx[b >> 4]; o[i * 2 + 1] = hx[b & 15]; }\n"
    "    o[n * 2] = 0;\n"
    "    return q;\n"
    "}\n"
    "static u64 __gt_entropy_int(u64 mx) {\n"
    "    i64 m = (i64)mx;\n"
    "    if (m <= 0) return 0;\n"
    "    return gt_rng_next() % (u64)m;\n"
    "}\n"
    "static u64 __gt_entropy_bytes(u64 nv) {\n"
    "    u64 n = nv, i, q; char *o;\n"
    "    if (n > 4096) n = 4096;\n"
    "    q = gt_alloc(n + 1); o = (char *)q;\n"
    "    for (i = 0; i < n; i++) o[i] = (char)(gt_rng_next() & 255);\n"
    "    o[n] = 0;\n"
    "    return q;\n"
    "}\n"
    "static u64 __gt_entropy_uuid(void) {\n"
    "    static const char *hx = \"0123456789abcdef\";\n"
    "    u64 q = gt_alloc(37); char *o = (char *)q; int i, k = 0; unsigned char b[16];\n"
    "    for (i = 0; i < 16; i++) b[i] = (unsigned char)(gt_rng_next() & 255);\n"
    "    b[6] = (unsigned char)((b[6] & 0x0f) | 0x40);\n"
    "    b[8] = (unsigned char)((b[8] & 0x3f) | 0x80);\n"
    "    for (i = 0; i < 16; i++) {\n"
    "        if (i == 4 || i == 6 || i == 8 || i == 10) o[k++] = '-';\n"
    "        o[k++] = hx[b[i] >> 4]; o[k++] = hx[b[i] & 15];\n"
    "    }\n"
    "    o[k] = 0;\n"
    "    return q;\n"
    "}\n"
    "static u64 __gt_core_version(void) { return (u64)\"gtc 0.0.1-d\"; }\n"
    "static u64 __gt_core_echo(u64 p) { return p; }\n"
    "static u64 __gt_core_free(u64 p) { (void)p; return 0; }\n"
    "\n"
    "/* ---------------- JSON（字符串级） ---------------- */\n"
    "static u64 __gt_json_escape(u64 p) {\n"
    "    const char *s = (const char *)p; u64 n = 0, i, q; char *o; u64 k = 0;\n"
    "    static const char *hx = \"0123456789abcdef\";\n"
    "    if (!s) return (u64)gt_alloc(1);\n"
    "    while (s[n]) n++;\n"
    "    q = gt_alloc(n * 6 + 1); o = (char *)q;\n"
    "    for (i = 0; i < n; i++) {\n"
    "        unsigned char c = (unsigned char)s[i];\n"
    "        if (c == '\"') { o[k++] = '\\\\'; o[k++] = '\"'; }\n"
    "        else if (c == '\\\\') { o[k++] = '\\\\'; o[k++] = '\\\\'; }\n"
    "        else if (c == '\\n') { o[k++] = '\\\\'; o[k++] = 'n'; }\n"
    "        else if (c == '\\t') { o[k++] = '\\\\'; o[k++] = 't'; }\n"
    "        else if (c == '\\r') { o[k++] = '\\\\'; o[k++] = 'r'; }\n"
    "        else if (c < 0x20) { o[k++] = '\\\\'; o[k++] = 'u'; o[k++] = '0'; o[k++] = '0'; o[k++] = hx[c >> 4]; o[k++] = hx[c & 15]; }\n"
    "        else o[k++] = (char)c;\n"
    "    }\n"
    "    o[k] = 0;\n"
    "    return q;\n"
    "}\n"
    "static u64 __gt_json_dumps(u64 p) {\n"
    "    u64 e = __gt_json_escape(p), n = 0, q; char *o;\n"
    "    const char *s = (const char *)e;\n"
    "    while (s[n]) n++;\n"
    "    q = gt_alloc(n + 3); o = (char *)q;\n"
    "    o[0] = '\"';\n"
    "    { u64 i; for (i = 0; i < n; i++) o[i + 1] = s[i]; }\n"
    "    o[n + 1] = '\"'; o[n + 2] = 0;\n"
    "    return q;\n"
    "}\n"
    "static u64 __gt_json_loads(u64 p) {\n"
    "    const char *s = (const char *)p; u64 n = 0, i = 0, k = 0, q; char *o; int end;\n"
    "    if (!s) return (u64)gt_alloc(1);\n"
    "    while (s[n]) n++;\n"
    "    end = (int)n;\n"
    "    while (*s == ' ' || *s == '\\t' || *s == '\\n' || *s == '\\r') { s++; i++; }\n"
    "    if (*s == '\"') { s++; i++; if (end > (int)i && s[end - i - 1] == '\"') end--; }\n"
    "    q = gt_alloc((u64)(end - (int)i) + 1); o = (char *)q;\n"
    "    while (i < (u64)end) {\n"
    "        char c = *s++;\n"
    "        i++;\n"
    "        if (c == '\\\\' && i < (u64)end) {\n"
    "            char d = *s++;\n"
    "            i++;\n"
    "            if (d == 'n') o[k++] = '\\n';\n"
    "            else if (d == 't') o[k++] = '\\t';\n"
    "            else if (d == 'r') o[k++] = '\\r';\n"
    "            else if (d == 'b') o[k++] = (char)8;\n"
    "            else if (d == 'f') o[k++] = (char)12;\n"
    "            else if (d == 'u' && i + 4 <= (u64)end) {\n"
    "                int h = 0, j;\n"
    "                for (j = 0; j < 4; j++) { char hc = *s++; i++; h = h * 16 + (hc <= '9' ? hc - '0' : (hc >= 'a' ? hc - 'a' + 10 : hc - 'A' + 10)); }\n"
    "                o[k++] = (char)(h < 128 ? h : '?');\n"
    "            } else o[k++] = d;\n"
    "        } else o[k++] = c;\n"
    "    }\n"
    "    o[k] = 0;\n"
    "    return q;\n"
    "}\n"
    "static u64 __gt_json_minify(u64 p) {\n"
    "    const char *s = (const char *)p; u64 n = 0, i, k = 0, q; char *o; int instr = 0;\n"
    "    if (!s) return (u64)gt_alloc(1);\n"
    "    while (s[n]) n++;\n"
    "    q = gt_alloc(n + 1); o = (char *)q;\n"
    "    for (i = 0; i < n; i++) {\n"
    "        char c = s[i];\n"
    "        if (instr) { o[k++] = c; if (c == '\\\\' && i + 1 < n) o[k++] = s[++i]; else if (c == '\"') instr = 0; continue; }\n"
    "        if (c == '\"') { instr = 1; o[k++] = c; continue; }\n"
    "        if (c == ' ' || c == '\\t' || c == '\\n' || c == '\\r') continue;\n"
    "        o[k++] = c;\n"
    "    }\n"
    "    o[k] = 0;\n"
    "    return q;\n"
    "}\n"
    "static u64 __gt_json_pretty(u64 p) {\n"
    "    const char *s = (const char *)p; u64 n = 0, i, k = 0, q; char *o; int instr = 0, depth = 0; u64 cap;\n"
    "    if (!s) return (u64)gt_alloc(1);\n"
    "    while (s[n]) n++;\n"
    "    cap = n * 4 + 64;\n"
    "    q = gt_alloc(cap); o = (char *)q;\n"
    "    for (i = 0; i < n; i++) {\n"
    "        char c = s[i];\n"
    "        if (instr) { o[k++] = c; if (c == '\\\\' && i + 1 < n) o[k++] = s[++i]; else if (c == '\"') instr = 0; continue; }\n"
    "        if (c == '\"') { instr = 1; o[k++] = c; continue; }\n"
    "        if (c == ' ' || c == '\\t' || c == '\\n' || c == '\\r') continue;\n"
    "        if (c == '{' || c == '[') { int j; o[k++] = c; depth++; o[k++] = '\\n'; for (j = 0; j < depth; j++) { o[k++] = ' '; o[k++] = ' '; } }\n"
    "        else if (c == '}' || c == ']') { int j; depth--; if (depth < 0) depth = 0; o[k++] = '\\n'; for (j = 0; j < depth; j++) { o[k++] = ' '; o[k++] = ' '; } o[k++] = c; }\n"
    "        else if (c == ',') { int j; o[k++] = c; o[k++] = '\\n'; for (j = 0; j < depth; j++) { o[k++] = ' '; o[k++] = ' '; } }\n"
    "        else if (c == ':') { o[k++] = c; o[k++] = ' '; }\n"
    "        else o[k++] = c;\n"
    "    }\n"
    "    o[k] = 0;\n"
    "    return q;\n"
    "}\n"
    "static u64 __gt_json_valid(u64 p) {\n"
    "    const char *s = (const char *)p; int depth = 0, instr = 0; u64 i = 0;\n"
    "    if (!s) return 0;\n"
    "    while (s[i]) {\n"
    "        char c = s[i];\n"
    "        if (instr) { if (c == '\\\\' && s[i + 1]) i++; else if (c == '\"') instr = 0; }\n"
    "        else if (c == '\"') instr = 1;\n"
    "        else if (c == '{' || c == '[') depth++;\n"
    "        else if (c == '}' || c == ']') { depth--; if (depth < 0) return 0; }\n"
    "        i++;\n"
    "    }\n"
    "    return (u64)(depth == 0 && !instr);\n"
    "}\n"
    "static u64 __gt_json_number(u64 v) { return __gt_int_str(v); }\n"
    "static u64 __gt_json_number_f(u64 v) { return __gt_f64_str(v); }\n"
    "static u64 __gt_json_bool(u64 v) { return v ? (u64)\"true\" : (u64)\"false\"; }\n"
    "static u64 __gt_json_null(void) { return (u64)\"null\"; }\n"
    "static u64 __gt_json_array(u64 p) {\n"
    "    u64 n = __gt_count_items(p), i; GtVec *v = gt_vnew(); char *o; u64 q; u64 total = 2;\n"
    "    for (i = 0; i < n; i++) gt_vpush(v, __gt_item_at(p, i));\n"
    "    for (i = 0; i < v->n; i++) total += gt_slen(v->d[i]) + 2;\n"
    "    q = gt_alloc(total + 2); o = (char *)q;\n"
    "    { u64 k = 0; o[k++] = '[';\n"
    "      for (i = 0; i < v->n; i++) { const char *s = (const char *)v->d[i]; u64 j; if (i) { o[k++] = ','; o[k++] = ' '; } for (j = 0; s[j]; j++) o[k++] = s[j]; }\n"
    "      o[k++] = ']'; o[k] = 0; }\n"
    "    return q;\n"
    "}\n"
    "static u64 __gt_json_object(u64 p) {\n"
    "    const char *s = (const char *)p; u64 n = 0, i = 0, q, cap; char *o; u64 k = 0; int first = 1;\n"
    "    if (!s) return (u64)\"{\";\n"
    "    while (s[n]) n++;\n"
    "    cap = n * 2 + 64;\n"
    "    q = gt_alloc(cap); o = (char *)q;\n"
    "    o[k++] = '{';\n"
    "    while (i < n) {\n"
    "        u64 ks = i, ke, vs, ve;\n"
    "        while (i < n && s[i] != '=' && s[i] != ';') i++;\n"
    "        ke = i;\n"
    "        if (i >= n || s[i] != '=') { if (i < n) i++; continue; }\n"
    "        vs = ++i;\n"
    "        while (i < n && s[i] != ';') i++;\n"
    "        ve = i;\n"
    "        if (i < n) i++;\n"
    "        if (ke <= ks) continue;\n"
    "        if (!first) { o[k++] = ','; o[k++] = ' '; }\n"
    "        first = 0;\n"
    "        o[k++] = '\"';\n"
    "        { u64 j; for (j = ks; j < ke; j++) o[k++] = s[j]; }\n"
    "        o[k++] = '\"'; o[k++] = ':'; o[k++] = ' ';\n"
    "        { u64 j; for (j = vs; j < ve; j++) o[k++] = s[j]; }\n"
    "    }\n"
    "    o[k++] = '}';\n"
    "    o[k] = 0;\n"
    "    return q;\n"
    "}\n"
    "\n"
    "/* ---------------- TOML（字符串级） ---------------- */\n"
    "static u64 __gt_toml_loads(u64 p) {\n"
    "    const char *s = (const char *)p; u64 n = 0, i = 0, q, cap; char *o; u64 k = 0; int first = 1;\n"
    "    if (!s) return (u64)gt_alloc(1);\n"
    "    while (s[n]) n++;\n"
    "    cap = n + 16;\n"
    "    q = gt_alloc(cap); o = (char *)q;\n"
    "    while (i < n) {\n"
    "        u64 ls = i, le, eq = 0, j;\n"
    "        while (i < n && s[i] != '\\n') i++;\n"
    "        le = i;\n"
    "        if (i < n) i++;\n"
    "        while (ls < le && (s[ls] == ' ' || s[ls] == '\\t')) ls++;\n"
    "        while (le > ls && (s[le - 1] == ' ' || s[le - 1] == '\\t' || s[le - 1] == '\\r')) le--;\n"
    "        if (ls >= le || s[ls] == '#' || s[ls] == '[') continue;\n"
    "        for (j = ls; j < le; j++) if (s[j] == '=') { eq = j; break; }\n"
    "        if (!eq) continue;\n"
    "        if (!first) o[k++] = ';';\n"
    "        first = 0;\n"
    "        { u64 a = ls, b = eq;\n"
    "          while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\\t')) b--;\n"
    "          for (j = a; j < b; j++) o[k++] = s[j]; }\n"
    "        o[k++] = '=';\n"
    "        { u64 a = eq + 1, b = le;\n"
    "          while (a < b && (s[a] == ' ' || s[a] == '\\t')) a++;\n"
    "          if (a < b && s[a] == '\"' && s[b - 1] == '\"') { a++; b--; }\n"
    "          for (j = a; j < b; j++) o[k++] = s[j]; }\n"
    "    }\n"
    "    o[k] = 0;\n"
    "    return q;\n"
    "}\n"
    "static u64 __gt_toml_dumps(u64 p) {\n"    "    const char *s = (const char *)p; u64 n = 0, i = 0, q, cap; char *o; u64 k = 0;\n"
    "    if (!s) return (u64)gt_alloc(1);\n"
    "    while (s[n]) n++;\n"
    "    cap = n * 2 + 16;\n"
    "    q = gt_alloc(cap); o = (char *)q;\n"
    "    while (i < n) {\n"
    "        u64 ks = i, ke, vs, ve, j;\n"
    "        while (i < n && s[i] != '=' && s[i] != ';') i++;\n"
    "        ke = i;\n"
    "        if (i >= n) break;\n"
    "        vs = ++i;\n"
    "        while (i < n && s[i] != ';') i++;\n"
    "        ve = i;\n"
    "        if (i < n) i++;\n"
    "        for (j = ks; j < ke; j++) o[k++] = s[j];\n"
    "        o[k++] = ' '; o[k++] = '='; o[k++] = ' ';\n"
    "        o[k++] = '\"';\n"
    "        for (j = vs; j < ve; j++) o[k++] = s[j];\n"
    "        o[k++] = '\"'; o[k++] = '\\n';\n"
    "    }\n"
    "    o[k] = 0;\n"
    "    return q;\n"
    "}\n"
    "\n"
    "/* ---------------- 加密（SHA-256 / hex） ---------------- */\n"
    "static u32 gt_rotr(u32 x, int n) { return (x >> n) | (x << (32 - n)); }\n"
    "static const u32 gt_sha_k[64] = {\n"
    "    0x428a2f98u,0x71374491u,0xb5c0fbcfu,0xe9b5dba5u,0x3956c25bu,0x59f111f1u,0x923f82a4u,0xab1c5ed5u,\n"
    "    0xd807aa98u,0x12835b01u,0x243185beu,0x550c7dc3u,0x72be5d74u,0x80deb1feu,0x9bdc06a7u,0xc19bf174u,\n"
    "    0xe49b69c1u,0xefbe4786u,0x0fc19dc6u,0x240ca1ccu,0x2de92c6fu,0x4a7484aau,0x5cb0a9dcu,0x76f988dau,\n"
    "    0x983e5152u,0xa831c66du,0xb00327c8u,0xbf597fc7u,0xc6e00bf3u,0xd5a79147u,0x06ca6351u,0x14292967u,\n"
    "    0x27b70a85u,0x2e1b2138u,0x4d2c6dfcu,0x53380d13u,0x650a7354u,0x766a0abbu,0x81c2c92eu,0x92722c85u,\n"
    "    0xa2bfe8a1u,0xa81a664bu,0xc24b8b70u,0xc76c51a3u,0xd192e819u,0xd6990624u,0xf40e3585u,0x106aa070u,\n"
    "    0x19a4c116u,0x1e376c08u,0x2748774cu,0x34b0bcb5u,0x391c0cb3u,0x4ed8aa4au,0x5b9cca4fu,0x682e6ff3u,\n"
    "    0x748f82eeu,0x78a5636fu,0x84c87814u,0x8cc70208u,0x90befffau,0xa4506cebu,0xbef9a3f7u,0xc67178f2u\n"
    "};\n"
    "static void gt_sha256_raw(const unsigned char *msg, u64 len, unsigned char *out) {\n"
    "    u32 h[8]; u32 w[64]; unsigned char blk[64]; u64 off = 0, total; int i;\n"
    "    h[0]=0x6a09e667u; h[1]=0xbb67ae85u; h[2]=0x3c6ef372u; h[3]=0xa54ff53au;\n"
    "    h[4]=0x510e527fu; h[5]=0x9b05688cu; h[6]=0x1f83d9abu; h[7]=0x5be0cd19u;\n"
    "    total = ((len + 9 + 63) / 64) * 64;\n"
    "    while (off < total) {\n"
    "        u64 bi;\n"
    "        for (bi = 0; bi < 64; bi++) {\n"
    "            u64 pos = off + bi;\n"
    "            if (pos < len) blk[bi] = msg[pos];\n"
    "            else if (pos == len) blk[bi] = 0x80;\n"
    "            else if (pos >= total - 8) { u64 bits = len * 8; blk[bi] = (unsigned char)(bits >> (8 * (total - 1 - pos))); }\n"
    "            else blk[bi] = 0;\n"
    "        }\n"
    "        for (i = 0; i < 16; i++) w[i] = ((u32)blk[i*4] << 24) | ((u32)blk[i*4+1] << 16) | ((u32)blk[i*4+2] << 8) | (u32)blk[i*4+3];\n"
    "        for (i = 16; i < 64; i++) {\n"
    "            u32 s0 = gt_rotr(w[i-15],7) ^ gt_rotr(w[i-15],18) ^ (w[i-15] >> 3);\n"
    "            u32 s1 = gt_rotr(w[i-2],17) ^ gt_rotr(w[i-2],19) ^ (w[i-2] >> 10);\n"
    "            w[i] = w[i-16] + s0 + w[i-7] + s1;\n"
    "        }\n"
    "        {\n"
    "            u32 a=h[0],b=h[1],c=h[2],d=h[3],e=h[4],f=h[5],g=h[6],hh=h[7];\n"
    "            for (i = 0; i < 64; i++) {\n"
    "                u32 S1 = gt_rotr(e,6) ^ gt_rotr(e,11) ^ gt_rotr(e,25);\n"
    "                u32 ch = (e & f) ^ ((~e) & g);\n"
    "                u32 t1 = hh + S1 + ch + gt_sha_k[i] + w[i];\n"
    "                u32 S0 = gt_rotr(a,2) ^ gt_rotr(a,13) ^ gt_rotr(a,22);\n"
    "                u32 mj = (a & b) ^ (a & c) ^ (b & c);\n"
    "                u32 t2 = S0 + mj;\n"
    "                hh = g; g = f; f = e; e = d + t1; d = c; c = b; b = a; a = t1 + t2;\n"
    "            }\n"
    "            h[0]+=a; h[1]+=b; h[2]+=c; h[3]+=d; h[4]+=e; h[5]+=f; h[6]+=g; h[7]+=hh;\n"
    "        }\n"
    "        off += 64;\n"
    "    }\n"
    "    for (i = 0; i < 8; i++) {\n"
    "        out[i*4] = (unsigned char)(h[i] >> 24); out[i*4+1] = (unsigned char)(h[i] >> 16);\n"
    "        out[i*4+2] = (unsigned char)(h[i] >> 8); out[i*4+3] = (unsigned char)h[i];\n"
    "    }\n"
    "}\n"
    "static u64 gt_hex_of(const unsigned char *b, u64 n) {\n"
    "    static const char *hx = \"0123456789abcdef\";\n"
    "    u64 q = gt_alloc(n * 2 + 1), i; char *o = (char *)q;\n"
    "    for (i = 0; i < n; i++) { o[i*2] = hx[b[i] >> 4]; o[i*2+1] = hx[b[i] & 15]; }\n"
    "    o[n*2] = 0;\n"
    "    return q;\n"
    "}\n"
    "static u64 __gt_sha256(u64 p) {\n"
    "    const unsigned char *s = (const unsigned char *)p; u64 n = 0; unsigned char d[32];\n"
    "    if (!s) s = (const unsigned char *)\"\";\n"
    "    while (s[n]) n++;\n"
    "    gt_sha256_raw(s, n, d);\n"
    "    return gt_hex_of(d, 32);\n"
    "}\n"
    "static u64 __gt_hmac_sha256(u64 kp, u64 mp) {\n"
    "    unsigned char key[64], ipad[64], opad[64], inner[32], d[32];\n"
    "    const unsigned char *k = (const unsigned char *)kp, *m = (const unsigned char *)mp;\n"
    "    u64 kn = 0, mn = 0, i;\n"
    "    unsigned char *buf; u64 q;\n"
    "    if (!k) k = (const unsigned char *)\"\";\n"
    "    if (!m) m = (const unsigned char *)\"\";\n"
    "    while (k[kn]) kn++; while (m[mn]) mn++;\n"
    "    if (kn > 64) { gt_sha256_raw(k, kn, d); for (i = 0; i < 32; i++) key[i] = d[i]; for (i = 32; i < 64; i++) key[i] = 0; }\n"
    "    else { for (i = 0; i < kn; i++) key[i] = k[i]; for (i = kn; i < 64; i++) key[i] = 0; }\n"
    "    for (i = 0; i < 64; i++) { ipad[i] = (unsigned char)(key[i] ^ 0x36); opad[i] = (unsigned char)(key[i] ^ 0x5c); }\n"
    "    buf = (unsigned char *)gt_alloc(64 + mn);\n"
    "    for (i = 0; i < 64; i++) buf[i] = ipad[i];\n"
    "    for (i = 0; i < mn; i++) buf[64 + i] = m[i];\n"
    "    gt_sha256_raw(buf, 64 + mn, inner);\n"
    "    buf = (unsigned char *)gt_alloc(64 + 32);\n"
    "    for (i = 0; i < 64; i++) buf[i] = opad[i];\n"
    "    for (i = 0; i < 32; i++) buf[64 + i] = inner[i];\n"
    "    gt_sha256_raw(buf, 96, d);\n"
    "    q = gt_hex_of(d, 32);\n"
    "    return q;\n"
    "}\n"
    "static u64 __gt_hex_encode(u64 p) {\n"
    "    const unsigned char *s = (const unsigned char *)p; u64 n = 0;\n"
    "    if (!s) return (u64)gt_alloc(1);\n"
    "    while (s[n]) n++;\n"
    "    return gt_hex_of(s, n);\n"
    "}\n"
    "static u64 __gt_hex_decode(u64 p) {\n"
    "    const char *s = (const char *)p; u64 n = 0, i, q; char *o; u64 k = 0;\n"
    "    if (!s) return (u64)gt_alloc(1);\n"
    "    while (s[n]) n++;\n"
    "    q = gt_alloc(n / 2 + 1); o = (char *)q;\n"
    "    for (i = 0; i + 1 < n; i += 2) {\n"
    "        char a = s[i], b2 = s[i + 1];\n"
    "        int hi = a <= '9' ? a - '0' : (a >= 'a' ? a - 'a' + 10 : a - 'A' + 10);\n"
    "        int lo = b2 <= '9' ? b2 - '0' : (b2 >= 'a' ? b2 - 'a' + 10 : b2 - 'A' + 10);\n"
    "        o[k++] = (char)((hi << 4) | lo);\n"
    "    }\n"
    "    o[k] = 0;\n"
    "    return q;\n"
    "}\n"
    "static u64 __gt_sha256_hexlen(void) { return 64; }\n"
    "static u64 __gt_sha512_hexlen(void) { return 128; }\n"
    "\n";

/* ---------------- 辅助 ---------------- */

static int func_index(Cg *c, const char *name) {
    uint32_t i;
    for (i = 0; i < c->nfuncs; i++) {
        if (strcmp(c->funcs[i]->name, name) == 0) return (int)i;
    }
    return -1;
}

static void add_extern(Cg *c, const char *name) {
    uint32_t i;
    for (i = 0; i < c->nexterns; i++) {
        if (strcmp(c->externs[i], name) == 0) return;
    }
    c->externs = (char **)gt_xrealloc(c->externs, sizeof(char *) * (c->nexterns + 1));
    c->externs[c->nexterns++] = gt_xstrdup(name);
}

static int is_string_sym(const char *name) {
    uint32_t i, n = gt_front_string_count();
    for (i = 0; i < n; i++) {
        const GtStrLit *lit = gt_front_string_at(i);
        if (lit && strcmp(lit->name, name) == 0) return 1;
    }
    return 0;
}

static void emit_callee(Cg *c, const char *name) {
    int idx = func_index(c, name);
    if (idx >= 0) {
        if (strcmp(name, "main") == 0) o(c, "main");
        else of(c, "gtf_%d", idx);
    } else {
        o(c, name);
    }
}

static void emit_opnd(Cg *c, const GtOperand *op) {
    if (op->kind == GT_OK_VREG) of(c, "vr[%d]", op->id);
    else if (op->kind == GT_OK_IMM) of(c, "((u64)%lldLL)", (long long)op->imm);
    else o(c, "0ULL");
}

static void emit_mem(Cg *c, const GtOperand *m) {
    o(c, "(");
    if (m->id >= 0) of(c, "vr[%d]", m->id);
    else o(c, "0ULL");
    if (m->index >= 0) of(c, " + vr[%d] * %dULL", m->index, m->scale ? m->scale : 1);
    if (m->disp) of(c, " + %dLL", m->disp);
    o(c, ")");
}

static const char *cond_expr(int cc) {
    switch (cc) {
    case GT_CC_E: return "ga == gb";
    case GT_CC_NE: return "ga != gb";
    case GT_CC_L: return "(i64)ga < (i64)gb";
    case GT_CC_LE: return "(i64)ga <= (i64)gb";
    case GT_CC_G: return "(i64)ga > (i64)gb";
    case GT_CC_GE: return "(i64)ga >= (i64)gb";
    case GT_CC_B: return "ga < gb";
    case GT_CC_BE: return "ga <= gb";
    case GT_CC_A: return "ga > gb";
    case GT_CC_AE: return "ga >= gb";
    case GT_CC_S: return "((i64)ga < 0)";
    case GT_CC_NS: return "((i64)ga >= 0)";
    default: return "0";
    }
}

static int asm_find(Cg *c, const char *text) {
    uint32_t i;
    if (!text) return -1;
    for (i = 0; i < c->nasms; i++) {
        if (strcmp(c->asms[i].text, text) == 0) return (int)i;
    }
    return -1;
}

/* GT_OP_ASM 的 ops[1].sym 是前端字符串池里的名字（形如 __gt_sN），
 * 这里取回实际文本（前端字符串表保存了原始字节）。 */
static char *asm_text_of(const char *sym) {
    uint32_t i;
    if (!sym) return NULL;
    for (i = 0; i < gt_front_string_count(); i++) {
        const GtStrLit *lit = gt_front_string_at(i);
        char *t;
        if (!lit || !lit->name || strcmp(lit->name, sym) != 0) continue;
        t = (char *)malloc((size_t)lit->len + 1);
        if (!t) return NULL;
        memcpy(t, lit->data, lit->len);
        t[lit->len] = '\0';
        return t;
    }
    return NULL;
}

/* 收集并汇编一段内联汇编文本；相同文本只汇编一次（去重）。返回索引，失败返回 -1。 */
static int asm_collect(Cg *c, const char *sym) {
    int idx = asm_find(c, sym);
    char err[1024];
    uint8_t *code = NULL;
    uint32_t len = 0;
    char *text;
    if (idx >= 0) return idx;
    text = asm_text_of(sym);
    if (!text) return -1;
    idx = (int)c->nasms;
    c->asms = (CgAsm *)gt_xrealloc(c->asms, sizeof(CgAsm) * (c->nasms + 1));
    c->asms[idx].text = sym;
    c->asms[idx].code = NULL;
    c->asms[idx].len = 0;
    c->nasms++;
    err[0] = '\0';
    if (!*text) { /* 空块：调用点直接得 0 */
        free(text);
        return idx;
    }
    if (!gt_nasm_assemble(text, c->bits, &code, &len, err, sizeof(err))) {
        gt_diag(GT_DIAG_ERROR, "内联汇编编译失败（目标 %u 位）: %s", (unsigned)c->bits,
                err[0] ? err : "未知错误");
        free(text);
        return -1;
    }
    free(text);
    c->asms[idx].code = code;
    c->asms[idx].len = len;
    return idx;
}

static void emit_asm_blobs(Cg *c) {
    uint32_t i, k;
    bool any = false;
    for (i = 0; i < c->nasms; i++) {
        if (!c->asms[i].code) continue;
        if (!any) {
            o(c, "/* 内联汇编机器码：置于 .text 段，按函数指针调用 */\n");
            any = true;
        }
        of(c, "__attribute__((section(\".text\"))) static const unsigned char __gt_asm_%u[] = {", i);
        for (k = 0; k < c->asms[i].len; k++) of(c, "%u,", (unsigned)c->asms[i].code[k]);
        o(c, "195};\n"); /* 尾部补 ret（0xC3）：块内未显式返回时也能安全回到调用点 */
    }
    if (any) o(c, "\n");
}

static void emit_inst(Cg *c, const GtInst *ins) {
    switch ((GtOp)ins->op) {
    case GT_OP_NOP:
        o(c, "  ;\n");
        break;
    case GT_OP_MOV:
        o(c, "  ");
        emit_opnd(c, &ins->ops[0]);
        o(c, " = ");
        emit_opnd(c, &ins->ops[1]);
        o(c, ";\n");
        break;
    case GT_OP_ADD:
    case GT_OP_SUB:
    case GT_OP_MUL:
    case GT_OP_AND:
    case GT_OP_OR:
    case GT_OP_XOR:
        o(c, "  ");
        emit_opnd(c, &ins->ops[0]);
        o(c, " = ");
        emit_opnd(c, &ins->ops[1]);
        of(c, " %s ", ins->op == GT_OP_ADD ? "+" : ins->op == GT_OP_SUB ? "-" : ins->op == GT_OP_MUL ? "*"
                      : ins->op == GT_OP_AND ? "&" : ins->op == GT_OP_OR ? "|" : "^");
        emit_opnd(c, &ins->ops[2]);
        o(c, ";\n");
        break;
    case GT_OP_DIV:
    case GT_OP_MOD:
        o(c, "  ");
        emit_opnd(c, &ins->ops[0]);
        o(c, " = (u64)((i64)");
        emit_opnd(c, &ins->ops[1]);
        o(c, (GtOp)ins->op == GT_OP_DIV ? " / (i64)" : " % (i64)");
        emit_opnd(c, &ins->ops[2]);
        o(c, ");\n");
        break;
    case GT_OP_NOT:
        o(c, "  ");
        emit_opnd(c, &ins->ops[0]);
        o(c, " = ~");
        emit_opnd(c, &ins->ops[1]);
        o(c, ";\n");
        break;
    case GT_OP_NEG:
        o(c, "  ");
        emit_opnd(c, &ins->ops[0]);
        o(c, " = (u64)(0 - ");
        emit_opnd(c, &ins->ops[1]);
        o(c, ");\n");
        break;
    case GT_OP_SHL:
        o(c, "  ");
        emit_opnd(c, &ins->ops[0]);
        o(c, " = ");
        emit_opnd(c, &ins->ops[1]);
        o(c, " << (");
        emit_opnd(c, &ins->ops[2]);
        o(c, " & 63ULL);\n");
        break;
    case GT_OP_SHR:
    case GT_OP_SAR:
        o(c, "  ");
        emit_opnd(c, &ins->ops[0]);
        o(c, (GtOp)ins->op == GT_OP_SHR ? " = " : " = (u64)((i64)");
        emit_opnd(c, &ins->ops[1]);
        o(c, (GtOp)ins->op == GT_OP_SHR ? " >> (" : " >> (");
        emit_opnd(c, &ins->ops[2]);
        o(c, (GtOp)ins->op == GT_OP_SHR ? " & 63ULL);\n" : " & 63ULL));\n");
        break;
    case GT_OP_CMP:
    case GT_OP_TEST:
        o(c, "  ga = ");
        emit_opnd(c, &ins->ops[0]);
        if ((GtOp)ins->op == GT_OP_CMP) {
            o(c, "; gb = ");
            emit_opnd(c, &ins->ops[1]);
        } else {
            o(c, " & ");
            emit_opnd(c, &ins->ops[1]);
            o(c, "; gb = 0");
        }
        o(c, ";\n");
        break;
    case GT_OP_JMP:
        of(c, "  goto Lbb%d;\n", ins->ops[0].id);
        break;
    case GT_OP_JCC:
        of(c, "  if (%s) goto Lbb%d;\n", cond_expr((int)ins->ops[0].imm), ins->ops[1].id);
        break;
    case GT_OP_CALL: {
        uint32_t i;
        o(c, "  ");
        emit_opnd(c, &ins->ops[0]);
        o(c, " = ");
        emit_callee(c, ins->ops[1].sym);
        o(c, "(");
        for (i = 2; i < ins->nops; i++) {
            if (i > 2) o(c, ", ");
            emit_opnd(c, &ins->ops[i]);
        }
        o(c, ");\n");
        break;
    }
    case GT_OP_CALLI: {
        /* 间接调用：ops[0]=dst，ops[1]=fnptr，ops[2..]=实参，最后一个是 env */
        uint32_t i, nargs = ins->nops > 3 ? ins->nops - 3 : 0;
        o(c, "  ");
        emit_opnd(c, &ins->ops[0]);
        o(c, " = ((u64 (*)(");
        for (i = 0; i <= nargs; i++) o(c, i ? ", u64" : "u64");
        o(c, "))");
        emit_opnd(c, &ins->ops[1]);
        o(c, ")(");
        for (i = 0; i < nargs; i++) {
            if (i) o(c, ", ");
            emit_opnd(c, &ins->ops[2 + i]);
        }
        if (nargs) o(c, ", ");
        emit_opnd(c, &ins->ops[2 + nargs]);
        o(c, ");\n");
        break;
    }
    case GT_OP_ASM: {
        int idx = asm_find(c, ins->ops[1].sym);
        o(c, "  ");
        emit_opnd(c, &ins->ops[0]);
        if (idx < 0 || !c->asms[idx].code) {
            o(c, " = 0;\n"); /* 汇编阶段已报错 */
            break;
        }
        if (c->bits == 32) {
            /* 32 位调用约定用 edx:eax 返回 64 位：只取 eax 并零扩展，避免高位残留 */
            of(c, " = (u64)((u32 (*)(void))(const void *)__gt_asm_%d)();\n", idx);
        } else {
            of(c, " = ((u64 (*)(void))(const void *)__gt_asm_%d)();\n", idx);
        }
        break;
    }
    case GT_OP_ARG:
        of(c, "  vr[%d] = fp%lld;\n", ins->ops[0].id, (long long)ins->ops[1].imm);
        break;
    case GT_OP_RET:
        if (ins->nops < 1) {
            o(c, "  return 0;\n");
        } else if (ins->ops[0].kind == GT_OK_IMM) {
            of(c, "  return ((u64)%lldLL);\n", (long long)ins->ops[0].imm);
        } else {
            o(c, "  return ");
            emit_opnd(c, &ins->ops[0]);
            o(c, ";\n");
        }
        break;
    case GT_OP_SAFEPOINT:
        o(c, "  ;\n");
        break;
    case GT_OP_TRAP:
        o(c, "  gt_trap();\n");
        break;
    case GT_OP_ADDR:
        o(c, "  ");
        emit_opnd(c, &ins->ops[0]);
        if (func_index(c, ins->ops[1].sym) >= 0) {
            o(c, " = gt_pv((const void *)");
            emit_callee(c, ins->ops[1].sym);
            o(c, ");\n");
            break;
        }
        o(c, " = gt_pv((const void *)");
        o(c, ins->ops[1].sym);
        o(c, ");\n");
        if (!is_string_sym(ins->ops[1].sym)) add_extern(c, ins->ops[1].sym);
        break;
    case GT_OP_LOAD:
        o(c, "  ");
        emit_opnd(c, &ins->ops[0]);
        o(c, " = gt_ld(");
        emit_mem(c, &ins->ops[1]);
        of(c, ", %dULL);\n", ins->ops[1].size ? ins->ops[1].size : 8);
        break;
    case GT_OP_STORE:
        o(c, "  gt_st(");
        emit_mem(c, &ins->ops[0]);
        o(c, ", ");
        emit_opnd(c, &ins->ops[1]);
        of(c, ", %dULL);\n", ins->ops[0].size ? ins->ops[0].size : 8);
        break;
    case GT_OP_LEA:
        o(c, "  ");
        emit_opnd(c, &ins->ops[0]);
        o(c, " = ");
        emit_mem(c, &ins->ops[1]);
        o(c, ";\n");
        break;
    default:
        of(c, "  /* unsupported LIR op %d */\n", (int)ins->op);
        break;
    }
}

static void emit_func(Cg *c, const GtFunc *f, uint32_t idx) {
    uint32_t i;
    int is_main = (strcmp(f->name, "main") == 0);
    if (is_main) o(c, "u64 main(");
    else of(c, "static u64 gtf_%u(", idx);
    for (i = 0; i < f->nparams; i++) {
        if (i) o(c, ", ");
        of(c, "u64 fp%u", i);
    }
    o(c, f->nparams ? ") {\n" : "void) {\n");
    of(c, "  u64 vr[%u]; u64 ga = 0, gb = 0;\n", f->vreg_count ? f->vreg_count : 1);
    for (i = 0; i < f->nblocks; i++) {
        const GtBlock *blk = &f->blocks[i];
        int32_t cur = blk->first;
        of(c, "Lbb%u:;\n", blk->id);
        while (cur >= 0) {
            const GtInst *ins = &f->insts[cur];
            emit_inst(c, ins);
            cur = ins->next;
        }
    }
    o(c, "  return 0;\n}\n\n");
}

char *gt_cgen_source(const GtFunc *const *funcs, uint32_t nfuncs, uint8_t bits) {
    Cg c;
    uint32_t i;
    char *result;
    memset(&c, 0, sizeof(c));
    c.b = gt_buf_new();
    c.funcs = funcs;
    c.nfuncs = nfuncs;
    c.bits = bits;

    o(&c, "/* generated by gtc C backend */\n");
    o(&c, bits == 32 ? "typedef unsigned int gt_word;\n" : "typedef unsigned long long gt_word;\n");
    o(&c, k_runtime);

    /* 内联汇编：先收集并汇编（宿主侧执行内嵌 NASM），再输出机器码数组 */
    for (i = 0; i < nfuncs; i++) {
        const GtFunc *f = funcs[i];
        uint32_t k;
        for (k = 0; k < f->ninsts; k++) {
            const GtInst *ins = &f->insts[k];
            if ((GtOp)ins->op == GT_OP_ASM && ins->nops > 1) asm_collect(&c, ins->ops[1].sym);
        }
    }
    emit_asm_blobs(&c);

    /* 字符串字面量 */
    for (i = 0; i < gt_front_string_count(); i++) {
        const GtStrLit *lit = gt_front_string_at(i);
        uint32_t k;
        if (!lit) continue;
        of(&c, "static const char %s[] = {", lit->name);
        for (k = 0; k < lit->len; k++) {
            of(&c, "%u,", (unsigned)(unsigned char)lit->data[k]);
        }
        o(&c, "0};\n");
    }

    /* 用户函数原型 */
    for (i = 0; i < nfuncs; i++) {
        const GtFunc *f = funcs[i];
        uint32_t k;
        if (strcmp(f->name, "main") == 0) {
            o(&c, "u64 main(");
        } else {
            of(&c, "static u64 gtf_%u(", i);
        }
        for (k = 0; k < f->nparams; k++) {
            if (k) o(&c, ", ");
            of(&c, "u64 fp%u", k);
        }
        o(&c, f->nparams ? ");\n" : "void);\n");
    }
    o(&c, "\n");

    /* 外部符号（非字符串 ADDR） */
    for (i = 0; i < nfuncs; i++) {
        const GtFunc *f = funcs[i];
        uint32_t k;
        for (k = 0; k < f->ninsts; k++) {
            const GtInst *ins = &f->insts[k];
            if ((GtOp)ins->op == GT_OP_ADDR && !is_string_sym(ins->ops[1].sym)) {
                add_extern(&c, ins->ops[1].sym);
            }
        }
    }
    for (i = 0; i < c.nexterns; i++) of(&c, "extern char %s[];\n", c.externs[i]);

    for (i = 0; i < nfuncs; i++) emit_func(&c, funcs[i], i);

    gt_buf_add(c.b, "", 1);
    result = (char *)gt_xmalloc(c.b->len);
    memcpy(result, c.b->data, c.b->len);
    gt_buf_free(c.b);
    for (i = 0; i < c.nexterns; i++) free(c.externs[i]);
    free(c.externs);
    for (i = 0; i < c.nasms; i++) free(c.asms[i].code);
    free(c.asms);
    return result;
}

void gt_cgen_free(char *src) { free(src); }

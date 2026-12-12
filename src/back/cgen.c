#include "gt_cgen.h"

#include "gt_front.h"
#include "gt_ir.h"
#include "gt_x64.h"

#include <stdarg.h>

/* LIR → 可移植 C 源码（含 C 运行时）。所有虚拟寄存器都映射为 u64 数组元素；
 * 控制流用 goto/label；调用保留符号名（用户函数改名为 gtf_<idx>）。 */

typedef struct Cg {
    GtBuf *b;
    const GtFunc *const *funcs;
    uint32_t nfuncs;
    uint8_t bits;
    char **externs;
    uint32_t nexterns;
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
    "static double gt_log(double x) { double y, y2, s, t; int i;\n"
    "    if (x <= 0.0) return 0.0; y = (x - 1.0) / (x + 1.0); y2 = y * y; s = 0.0; t = y;\n"
    "    for (i = 1; i < 120; i += 2) { s += t / (double)i; t *= y2; } return 2.0 * s; }\n"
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
    return result;
}

void gt_cgen_free(char *src) { free(src); }

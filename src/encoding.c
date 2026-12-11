#include "gt_encoding.h"

#include <stdarg.h>

#if defined(_WIN32)
#include <io.h>
#include <windows.h>
#else
#include <iconv.h>
#include <langinfo.h>
#include <locale.h>
#include <unistd.h>
#endif

typedef enum EncKind { ENC_UTF8 = 0, ENC_GBK, ENC_ANSI, ENC_ASCII } EncKind;

static EncKind g_enc = ENC_UTF8;
static const char *g_enc_name = "utf8";
#if defined(_WIN32)
static unsigned g_cp = 65001;
#else
static char g_codeset[64] = "UTF-8";
#endif

static int ci_equal(const char *a, const char *b) {
    while (*a && *b) {
        char ca = *a, cb = *b;
        if (ca >= 'A' && ca <= 'Z') ca = (char)(ca - 'A' + 'a');
        if (cb >= 'A' && cb <= 'Z') cb = (char)(cb - 'A' + 'a');
        if (ca != cb) return 0;
        a++;
        b++;
    }
    return *a == '\0' && *b == '\0';
}

#if !defined(_WIN32)
static int ci_contains(const char *hay, const char *needle) {
    size_t nl = strlen(needle);
    const char *p;
    for (p = hay; *p; p++) {
        size_t i;
        for (i = 0; i < nl; i++) {
            char ca = p[i], cb = needle[i];
            if (!ca) return 0;
            if (ca >= 'A' && ca <= 'Z') ca = (char)(ca - 'A' + 'a');
            if (cb >= 'A' && cb <= 'Z') cb = (char)(cb - 'A' + 'a');
            if (ca != cb) break;
        }
        if (i == nl) return 1;
    }
    return 0;
}
#endif /* !_WIN32 */

static size_t to_ascii(const char *utf8, char *out, size_t cap) {
    size_t n = 0;
    const unsigned char *p = (const unsigned char *)utf8;
    while (*p) {
        if (*p < 0x80) {
            if (n + 1 < cap) out[n] = (char)*p;
            n++;
            p++;
        } else {
            if (n + 1 < cap) out[n] = '?';
            n++;
            if ((*p & 0xE0) == 0xC0) p += 2;
            else if ((*p & 0xF0) == 0xE0) p += 3;
            else if ((*p & 0xF8) == 0xF0) p += 4;
            else p += 1;
        }
    }
    if (cap) out[n < cap ? n : cap - 1] = '\0';
    return n;
}

static size_t copy_utf8(const char *utf8, char *out, size_t cap) {
    size_t n = strlen(utf8);
    if (cap) {
        size_t c = n < cap - 1 ? n : cap - 1;
        memcpy(out, utf8, c);
        out[c] = '\0';
    }
    return n;
}

#if defined(_WIN32)
static size_t win_convert(unsigned cp, const char *utf8, char *out, size_t cap) {
    int wlen;
    int len;
    wchar_t *w;
    if (cp == 65001) return copy_utf8(utf8, out, cap);
    wlen = MultiByteToWideChar(CP_UTF8, 0, utf8, -1, NULL, 0);
    if (wlen <= 0) return to_ascii(utf8, out, cap);
    w = (wchar_t *)gt_xmalloc(sizeof(wchar_t) * (size_t)wlen);
    MultiByteToWideChar(CP_UTF8, 0, utf8, -1, w, wlen);
    len = WideCharToMultiByte(cp, 0, w, -1, NULL, 0, "?", NULL);
    if (len <= 0) {
        free(w);
        return to_ascii(utf8, out, cap);
    }
    if (cap) {
        char *tmp = (char *)gt_xmalloc((size_t)len);
        WideCharToMultiByte(cp, 0, w, -1, tmp, len, "?", NULL);
        {
            size_t c = (size_t)len - 1 < cap - 1 ? (size_t)len - 1 : cap - 1;
            memcpy(out, tmp, c);
            out[c] = '\0';
        }
        free(tmp);
    }
    free(w);
    return (size_t)(len - 1);
}
#else
static size_t iconv_convert(const char *codeset, const char *utf8, char *out, size_t cap) {
    iconv_t cd;
    char *inp = (char *)utf8;
    size_t inleft = strlen(utf8);
    char *outp = out;
    size_t outleft = cap ? cap - 1 : 0;
    size_t rc;
    if (!cap) return 0;
    if (ci_contains(codeset, "utf-8") || ci_contains(codeset, "utf8")) return copy_utf8(utf8, out, cap);
    cd = iconv_open(codeset, "UTF-8");
    if (cd == (iconv_t)-1) return to_ascii(utf8, out, cap);
    rc = iconv(cd, &inp, &inleft, &outp, &outleft);
    iconv_close(cd);
    *outp = '\0';
    if (rc == (size_t)-1 && outleft == 0) {
        /* 缓冲区不足：返回已转换长度 */
    }
    return (size_t)(outp - out);
}
#endif

size_t gt_out_convert(const char *target, const char *utf8, char *out, size_t cap) {
    if (!utf8 || !out || !cap) return 0;
    if (!target || ci_equal(target, "utf8") || ci_equal(target, "utf-8")) return copy_utf8(utf8, out, cap);
    if (ci_equal(target, "ascii") || ci_equal(target, "c")) return to_ascii(utf8, out, cap);
    if (ci_equal(target, "gbk") || ci_equal(target, "gb18030") || ci_equal(target, "cp936")) {
#if defined(_WIN32)
        return win_convert(936, utf8, out, cap);
#else
        return iconv_convert("GBK", utf8, out, cap);
#endif
    }
#if defined(_WIN32)
    return win_convert(GetACP(), utf8, out, cap);
#else
    return iconv_convert(g_codeset, utf8, out, cap);
#endif
}

void gt_out_init(void) {
    const char *env = getenv("GT_OUTPUT_ENCODING");
#if defined(_WIN32)
    UINT cp = GetConsoleOutputCP();
    int tty = _isatty(_fileno(stdout));
    if (!cp) cp = GetACP();
#else
    int tty = isatty(STDOUT_FILENO);
#endif
    if (env && env[0]) {
#if defined(_WIN32)
        if (ci_equal(env, "utf8") || ci_equal(env, "utf-8")) {
            g_enc = ENC_UTF8;
            g_enc_name = "utf8";
            g_cp = 65001;
        } else if (ci_equal(env, "gbk") || ci_equal(env, "cp936")) {
            g_enc = ENC_GBK;
            g_enc_name = "gbk";
            g_cp = 936;
        } else if (ci_equal(env, "ascii") || ci_equal(env, "c")) {
            g_enc = ENC_ASCII;
            g_enc_name = "ascii";
        } else {
            g_enc = ENC_ANSI;
            g_enc_name = "ansi";
            g_cp = cp;
        }
#else
        if (ci_equal(env, "utf8") || ci_equal(env, "utf-8")) {
            g_enc = ENC_UTF8;
            g_enc_name = "utf8";
        } else if (ci_equal(env, "gbk") || ci_equal(env, "cp936") || ci_equal(env, "gb18030")) {
            g_enc = ENC_GBK;
            g_enc_name = "gbk";
        } else if (ci_equal(env, "ascii") || ci_equal(env, "c")) {
            g_enc = ENC_ASCII;
            g_enc_name = "ascii";
        } else {
            g_enc = ENC_ANSI;
            g_enc_name = "ansi";
        }
#endif
        return;
    }
    /* 非终端（管道/重定向）：统一 UTF-8，便于 CI 与文件消费 */
    if (!tty) {
        g_enc = ENC_UTF8;
        g_enc_name = "utf8";
#if defined(_WIN32)
        g_cp = 65001;
#endif
        return;
    }
#if defined(_WIN32)
    g_cp = cp;
    if (cp == 65001) {
        g_enc = ENC_UTF8;
        g_enc_name = "utf8";
    } else if (cp == 936) {
        g_enc = ENC_GBK;
        g_enc_name = "gbk";
    } else {
        g_enc = ENC_ANSI;
        g_enc_name = "ansi";
    }
#else
    setlocale(LC_CTYPE, "");
    {
        const char *cs = nl_langinfo(CODESET);
        if (cs && cs[0]) snprintf(g_codeset, sizeof(g_codeset), "%s", cs);
    }
    if (ci_contains(g_codeset, "utf-8") || ci_contains(g_codeset, "utf8")) {
        g_enc = ENC_UTF8;
        g_enc_name = "utf8";
    } else if (ci_contains(g_codeset, "gb")) {
        g_enc = ENC_GBK;
        g_enc_name = "gbk";
    } else {
        g_enc = ENC_ANSI;
        g_enc_name = "ansi";
    }
#endif
}

const char *gt_out_encoding_name(void) {
    return g_enc_name;
}

size_t gt_out_encode(const char *utf8, char *out, size_t cap) {
    switch (g_enc) {
    case ENC_UTF8: return copy_utf8(utf8, out, cap);
    case ENC_ASCII: return to_ascii(utf8, out, cap);
    case ENC_GBK:
#if defined(_WIN32)
        return win_convert(936, utf8, out, cap);
#else
        return iconv_convert("GBK", utf8, out, cap);
#endif
    default:
#if defined(_WIN32)
        return win_convert(g_cp, utf8, out, cap);
#else
        return iconv_convert(g_codeset, utf8, out, cap);
#endif
    }
}

void gt_out_write(FILE *f, const char *utf8) {
    char stackbuf[1024];
    size_t need;
    if (!f || !utf8) return;
    need = gt_out_encode(utf8, stackbuf, sizeof(stackbuf));
    if (need + 1 <= sizeof(stackbuf)) {
        fwrite(stackbuf, 1, strlen(stackbuf), f);
        return;
    }
    {
        char *heap = (char *)gt_xmalloc(need + 1);
        gt_out_encode(utf8, heap, need + 1);
        fwrite(heap, 1, strlen(heap), f);
        free(heap);
    }
}

void gt_out_byte(FILE *f, int c) {
    if (!f) return;
    fputc(c, f);
}

void gt_fprintf(FILE *f, const char *fmt, ...) {
    va_list ap;
    va_list ap2;
    int need;
    char *buf;
    if (!f || !fmt) return;
    va_start(ap, fmt);
    va_copy(ap2, ap);
    need = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    if (need < 0) {
        va_end(ap2);
        return;
    }
    buf = (char *)gt_xmalloc((size_t)need + 1);
    vsnprintf(buf, (size_t)need + 1, fmt, ap2);
    va_end(ap2);
    gt_out_write(f, buf);
    free(buf);
}

void gt_printf(const char *fmt, ...) {
    va_list ap;
    va_list ap2;
    int need;
    char *buf;
    if (!fmt) return;
    va_start(ap, fmt);
    va_copy(ap2, ap);
    need = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    if (need < 0) {
        va_end(ap2);
        return;
    }
    buf = (char *)gt_xmalloc((size_t)need + 1);
    vsnprintf(buf, (size_t)need + 1, fmt, ap2);
    va_end(ap2);
    gt_out_write(stdout, buf);
    free(buf);
}

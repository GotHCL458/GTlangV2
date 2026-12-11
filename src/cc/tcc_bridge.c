#include "gt_cc.h"

#include "gt_common.h"

#include <stdio.h>
#include <string.h>

#ifdef GT_HAVE_TCC

#include <libtcc.h>
#include "config.h" /* 由 vendor/tinycc/configure 生成，提供 TCC_VERSION */

static void gt_cc_error_cb(void *opaque, const char *msg) {
    char *err = (char *)opaque;
    if (!err) return;
    size_t used = strlen(err);
    size_t cap = 4096; /* 与调用方缓冲区一致 */
    if (used + 1 < cap) {
        snprintf(err + used, cap - used, "%s", msg ? msg : "unknown error\n");
    }
}

/* 运行时库路径：GT_TCCDIR 指向 TCC 的 lib/tcc 目录（含 include/libtcc1.a） */
static void gt_cc_setup_libpath(TCCState *s) {
    const char *dir = getenv("GT_TCCDIR");
    if (dir && dir[0]) {
        tcc_set_lib_path(s, dir);
    }
}

bool gt_cc_available(void) {
    return true;
}

const char *gt_cc_version(void) {
#ifdef TCC_VERSION
    return "TinyCC " TCC_VERSION " (patched, embedded)";
#else
    return "TinyCC (patched, embedded)";
#endif
}

static int gt_cc_emit(const char *c_source, const char *out_path, int out_type, char *errbuf, size_t errcap) {
    TCCState *s;
    if (!c_source || !out_path) return -1;
    if (errbuf && errcap) errbuf[0] = '\0';
    s = tcc_new();
    if (!s) {
        if (errbuf && errcap) snprintf(errbuf, errcap, "tcc_new failed\n");
        return -1;
    }
    tcc_set_error_func(s, errbuf, gt_cc_error_cb);
    gt_cc_setup_libpath(s);
    tcc_set_output_type(s, out_type);
    if (tcc_compile_string(s, c_source) != 0) {
        tcc_delete(s);
        return -1;
    }
    if (tcc_output_file(s, out_path) != 0) {
        if (errbuf && errcap) snprintf(errbuf, errcap, "tcc_output_file failed\n");
        tcc_delete(s);
        return -1;
    }
    tcc_delete(s);
    return 0;
}

int gt_cc_compile(const char *c_source, const char *out_path, char *errbuf, size_t errcap) {
    return gt_cc_emit(c_source, out_path, TCC_OUTPUT_EXE, errbuf, errcap);
}

int gt_cc_compile_object(const char *c_source, const char *out_path, char *errbuf, size_t errcap) {
    return gt_cc_emit(c_source, out_path, TCC_OUTPUT_OBJ, errbuf, errcap);
}

int gt_cc_run_string(const char *c_source, char *errbuf, size_t errcap) {
    TCCState *s;
    int (*fn)(void);
    if (!c_source) return -1;
    if (errbuf && errcap) errbuf[0] = '\0';
    s = tcc_new();
    if (!s) {
        if (errbuf && errcap) snprintf(errbuf, errcap, "tcc_new failed\n");
        return -1;
    }
    tcc_set_error_func(s, errbuf, gt_cc_error_cb);
    gt_cc_setup_libpath(s);
    tcc_set_output_type(s, TCC_OUTPUT_MEMORY);
    if (tcc_compile_string(s, c_source) != 0) {
        tcc_delete(s);
        return -1;
    }
    if (tcc_relocate(s) != 0) {
        if (errbuf && errcap) snprintf(errbuf, errcap, "tcc_relocate failed\n");
        tcc_delete(s);
        return -1;
    }
    fn = (int (*)(void))tcc_get_symbol(s, "gt_probe");
    if (!fn) {
        if (errbuf && errcap) snprintf(errbuf, errcap, "symbol gt_probe not found\n");
        tcc_delete(s);
        return -1;
    }
    {
        int rc = fn();
        tcc_delete(s);
        return rc;
    }
}

#else /* !GT_HAVE_TCC */

bool gt_cc_available(void) {
    return false;
}

const char *gt_cc_version(void) {
    return "unavailable";
}

int gt_cc_compile(const char *c_source, const char *out_path, char *errbuf, size_t errcap) {
    GT_UNUSED(c_source);
    GT_UNUSED(out_path);
    if (errbuf && errcap) snprintf(errbuf, errcap, "this build has no embedded libtcc\n");
    return -1;
}

int gt_cc_compile_object(const char *c_source, const char *out_path, char *errbuf, size_t errcap) {
    GT_UNUSED(c_source);
    GT_UNUSED(out_path);
    if (errbuf && errcap) snprintf(errbuf, errcap, "this build has no embedded libtcc\n");
    return -1;
}

int gt_cc_run_string(const char *c_source, char *errbuf, size_t errcap) {
    GT_UNUSED(c_source);
    if (errbuf && errcap) snprintf(errbuf, errcap, "this build has no embedded libtcc\n");
    return -1;
}

#endif /* GT_HAVE_TCC */

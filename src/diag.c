#include "gt_diag.h"

#include "gt_encoding.h"

#include <stdarg.h>
#include <stdio.h>

static bool g_color = false;
static int g_errors = 0;

void gt_diag_set_color(bool enabled) {
    g_color = enabled;
}

static const char *level_color(GtDiagLevel level) {
    switch (level) {
    case GT_DIAG_ERROR: return "\x1b[1;31m";
    case GT_DIAG_WARN: return "\x1b[1;33m";
    default: return "\x1b[1;36m";
    }
}

static const char *level_name(GtDiagLevel level) {
    switch (level) {
    case GT_DIAG_ERROR: return "error";
    case GT_DIAG_WARN: return "warning";
    default: return "note";
    }
}

void gt_diag(GtDiagLevel level, const char *fmt, ...) {
    va_list ap;
    char msg[1024];
    if (!fmt) return;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);
    if (g_color) {
        gt_fprintf(stderr, "gtc: %s%s%s: %s\n", level_color(level), level_name(level), "\x1b[0m", msg);
    } else {
        gt_fprintf(stderr, "gtc: %s: %s\n", level_name(level), msg);
    }
    if (level == GT_DIAG_ERROR) g_errors++;
}

int gt_diag_errors(void) {
    return g_errors;
}

bool gt_diag_has_errors(void) {
    return g_errors > 0;
}

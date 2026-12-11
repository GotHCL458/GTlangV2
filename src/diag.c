#include "gt_diag.h"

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
    fputs("gtc: ", stderr);
    if (g_color) fputs(level_color(level), stderr);
    fputs(level_name(level), stderr);
    if (g_color) fputs("\x1b[0m", stderr);
    fputs(": ", stderr);
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
    if (level == GT_DIAG_ERROR) g_errors++;
}

int gt_diag_errors(void) {
    return g_errors;
}

bool gt_diag_has_errors(void) {
    return g_errors > 0;
}

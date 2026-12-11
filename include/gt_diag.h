#ifndef GT_DIAG_H
#define GT_DIAG_H

#include <stdbool.h>
#include <stddef.h>

typedef enum GtDiagLevel {
    GT_DIAG_ERROR = 0,
    GT_DIAG_WARN = 1,
    GT_DIAG_NOTE = 2
} GtDiagLevel;

void gt_diag_set_color(bool enabled);
void gt_diag(GtDiagLevel level, const char *fmt, ...);
int gt_diag_errors(void);
bool gt_diag_has_errors(void);

#endif /* GT_DIAG_H */

#ifndef GT_PLATFORM_H
#define GT_PLATFORM_H

#include <stdbool.h>
#include <stdio.h>

typedef enum GtPlatformKind {
    GT_PLATFORM_WINDOWS = 0,
    GT_PLATFORM_LINUX = 1,
    GT_PLATFORM_OTHER = 2
} GtPlatformKind;

typedef struct GtPlatform {
    GtPlatformKind kind;
    const char *os_name;     /* windows / linux */
    const char *host_target; /* x86_64-win64 / x86_64-linux */
    const char *obj_format;  /* PE/COFF / ELF64 */
    const char *exe_suffix;  /* ".exe" / "" */
    char path_sep;           /* '\\' / '/' */
} GtPlatform;

const GtPlatform *gt_platform(void);
const char *gt_platform_version_line(void);
void gt_platform_print_help(FILE *out);
void gt_platform_print_targets(FILE *out);
void gt_platform_print_doctor(FILE *out);

#endif /* GT_PLATFORM_H */

#include "gt_platform.h"

#define GT_IO_ADAPT 1
#include "gt_encoding.h"

#include "gt_cc.h"
#include "gt_common.h"

#if defined(_WIN32)
#define GT_HOST_WINDOWS 1
#else
#define GT_HOST_WINDOWS 0
#endif

#if GT_HOST_WINDOWS
#include <windows.h>
#else
#include <sys/time.h>
#include <time.h>
#endif

double gt_now_ms(void) {
#if GT_HOST_WINDOWS
    static LARGE_INTEGER freq;
    LARGE_INTEGER c;
    if (!freq.QuadPart) QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&c);
    return (double)c.QuadPart * 1000.0 / (double)freq.QuadPart;
#else
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (double)tv.tv_sec * 1000.0 + (double)tv.tv_usec / 1000.0;
#endif
}

double gt_process_age_ms(void) {
#if GT_HOST_WINDOWS
    FILETIME c, e, k, u, now;
    ULARGE_INTEGER a, b;
    GetSystemTimeAsFileTime(&now);
    if (!GetProcessTimes(GetCurrentProcess(), &c, &e, &k, &u)) return -1.0;
    a.LowPart = c.dwLowDateTime;
    a.HighPart = c.dwHighDateTime;
    b.LowPart = now.dwLowDateTime;
    b.HighPart = now.dwHighDateTime;
    return (double)(b.QuadPart - a.QuadPart) / 10000.0;
#else
    return -1.0;
#endif
}

static const GtPlatform g_platform = {
#if GT_HOST_WINDOWS
    GT_PLATFORM_WINDOWS, "windows", "x86_64-win64", "PE/COFF", ".exe", '\\'
#else
    GT_PLATFORM_LINUX, "linux", "x86_64-linux", "ELF64", "", '/'
#endif
};

const GtPlatform *gt_platform(void) {
    return &g_platform;
}

const char *gt_platform_version_line(void) {
#if GT_HOST_WINDOWS
    return "gtc 0.1.0-dev (windows-x64, PE/COFF, embedded-tcc)";
#else
    return "gtc 0.1.0-dev (linux-x64, ELF64, embedded-tcc)";
#endif
}

void gt_platform_print_help(FILE *out) {
#if GT_HOST_WINDOWS
    fputs(
        "gtc - GTLang V2 编译器（Windows x64 宿主）\n"
        "\n"
        "用法: gtc.exe <命令> [选项]\n"
        "\n"
        "命令:\n"
        "  build <src.gt> -o <app.exe>   编译并链接为 PE32+ 可执行文件\n"
        "                                默认目标 x86_64-win64，导入表仅含 kernel32.dll\n"
        "  check <src.gt>                只做词法/语法/类型/LIR 检查\n"
        "  demo hello [-o hello.exe]     生成 Win64 冒烟程序（验证编码器/COFF/PE 链接器/导入表）\n"
        "  demo isel  [--target=<id>] [-o isel.exe]\n"
        "                                LIR 程序经 isel/regalloc 链接（PE 或静态 ELF），退出码 42\n"
        "  demo cinterop --c-object=<obj> [--target=<id>] [-o out]\n"
        "                                调用内嵌 TCC 编译的 C 函数（互操作冒烟，退出码 42）\n"
        "  cc <file.c> -o <out.exe>      用内嵌改版 TCC 编译 C 源码（调试/互操作）\n"
        "  targets                       列出全部目标（含 32 位 Win32/ELF32）\n"
        "  doctor                        环境自检（工具链、目标、内嵌 TCC）\n"
        "  inspect <app.exe>             查看 PE/ELF/COFF 的段表/符号/重定位/导入\n"
        "  link <a.obj> ... -o <out>     把多个目标文件链接为 PE32/PE32+（--target/--entry）\n"
        "  help | --help                 显示本帮助\n"
        "  --version | -V                显示版本\n"
        "\n"
        "Windows 说明:\n"
        "  * 产物为 PE32+，入口 mainCRTStartup 由内嵌运行时提供\n"
        "  * 不需要 link.exe / MSVC 库 / MinGW 运行时\n"
        "  * 需要链接的系统库仅 kernel32.dll（自带链接器生成导入表）\n"
        "  * 环境变量 GT_HOME 默认 %%ProgramData%%\\gtc\n"
        "\n"
        "示例:\n"
        "  gtc.exe build hello.gt -o hello.exe\n"
        "  gtc.exe doctor\n",
        out);
#else
    fputs(
        "gtc - GTLang V2 编译器（Linux x64 宿主）\n"
        "\n"
        "用法: gtc <命令> [选项]\n"
        "\n"
        "命令:\n"
        "  build <src.gt> -o <app>       编译并链接为静态 ELF64（无 libc）\n"
        "                                默认目标 x86_64-linux，入口 _start，直连 syscall\n"
        "  check <src.gt>                只做词法/语法/类型/LIR 检查\n"
        "  demo hello [-o hello.exe]     生成 Win64 PE 冒烟程序（验证编码器/COFF/PE 链接器）\n"
        "  demo isel  [--target=<id>] [-o isel.exe]\n"
        "                                LIR 程序经 isel/regalloc 链接（PE 或静态 ELF），退出码 42\n"
        "  demo cinterop --c-object=<obj> [--target=<id>] [-o out]\n"
        "                                调用内嵌 TCC 编译的 C 函数（互操作冒烟，退出码 42）\n"
        "  cc <file.c> -o <out>          用内嵌改版 TCC 编译 C 源码（调试/互操作）\n"
        "  targets                       列出全部目标（含 32 位 Win32/ELF32）\n"
        "  doctor                        环境自检（工具链、目标、内嵌 TCC）\n"
        "  inspect <app>                 查看 ELF/PE/COFF 的段表/符号/重定位/导入\n"
        "  link <a.o> ... -o <out>       把多个目标文件链接为静态 ELF32/ELF64（--target/--entry）\n"
        "  help | --help                 显示本帮助\n"
        "  --version | -V                显示版本\n"
        "\n"
        "Linux 说明:\n"
        "  * 产物为静态 ELF64，不链接 libc / ld-linux，无 PT_INTERP\n"
        "  * 文件 IO、内存映射、线程全部走系统调用（syscall 指令）\n"
        "  * 自检: ldd ./<产物> 应显示 not a dynamic executable\n"
        "  * 环境变量 GT_HOME 默认 /usr/local/share/gtc\n"
        "\n"
        "示例:\n"
        "  gtc build hello.gt -o hello && ./hello\n"
        "  gtc doctor\n",
        out);
#endif
}

void gt_platform_print_targets(FILE *out) {
    const char *host = g_platform.host_target;
    fprintf(out, "%-16s %-5s %-8s %-8s %-10s %s\n", "target", "bits", "os", "object", "abi", "status");
    fprintf(out, "%-16s %-5s %-8s %-8s %-10s %s\n", "----------------", "-----", "--------", "--------", "----------", "------");

    struct {
        const char *id;
        const char *bits;
        const char *os;
        const char *obj;
        const char *abi;
    } rows[] = {
        {"x86_64-win64", "64", "windows", "COFF64", "Win64"},
        {"x86_64-linux", "64", "linux", "ELF64", "SysV64"},
        {"x86_64-none", "64", "bare", "ELF64/bin", "custom"},
        {"i686-win32", "32", "windows", "COFF32", "cdecl/stdcall"},
        {"i686-linux", "32", "linux", "ELF32", "SysV-i386"},
        {"i686-none", "32", "bare", "ELF32/bin", "custom"},
    };
    size_t i;
    for (i = 0; i < GT_ARRAY_LEN(rows); i++) {        fprintf(out, "%-16s %-5s %-8s %-8s %-10s %s\n", rows[i].id, rows[i].bits, rows[i].os, rows[i].obj,
                rows[i].abi, strcmp(rows[i].id, host) == 0 ? "native" : "available");
    }
    fputc('\n', out);
    fprintf(out, "host target: %s\n", host);
}

void gt_platform_print_doctor(FILE *out) {
    fprintf(out, "gtc doctor\n");
    fprintf(out, "  version       : %s\n", gt_platform_version_line());
    fprintf(out, "  output enc    : %s（自适配；GT_OUTPUT_ENCODING 可覆盖）\n", gt_out_encoding_name());
    {
        double age = gt_process_age_ms();
        if (age >= 0.0) fprintf(out, "  startup       : 进程创建→当前 %.1f ms（GT_TRACE=1 查看耗时明细）\n", age);
    }
    fprintf(out, "  host os       : %s\n", g_platform.os_name);
    fprintf(out, "  host target   : %s\n", g_platform.host_target);
    fprintf(out, "  object format : %s\n", g_platform.obj_format);
#if GT_HOST_WINDOWS
    fprintf(out, "  link model    : built-in PE linker (imports: kernel32.dll only)\n");
    fprintf(out, "  external ld   : not required\n");
    fprintf(out, "  crt/libc      : not required (runtime embedded)\n");
#else
    fprintf(out, "  link model    : built-in static ELF linker (no PT_INTERP)\n");
    fprintf(out, "  external ld   : not required\n");
    fprintf(out, "  libc          : not required (raw syscalls)\n");
#endif
    fprintf(out, "  embedded tcc  : %s\n", gt_cc_available() ? gt_cc_version() : "unavailable (build without libtcc)");
    fprintf(out, "  backend       : self-made x86 encoder (x86-64 + i386)\n");
    fprintf(out, "  codegen       : B3（isel/regalloc + COFF/ELF 写出 + PE/ELF 链接 + 查看器）\n");
    fprintf(out, "  free-standing : supported targets: x86_64-none, i686-none\n");
}

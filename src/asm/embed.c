#include "gt_nasm.h"

#include <errno.h>

#ifdef _WIN32
#include <direct.h>
#include <process.h>
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

/* ---------------- 内嵌 NASM 发行版的运行期装配 ----------------
 * 流程：base64 解码内嵌可执行文件 → 落盘到 <tmp>/gtc-nasm-<pid>/ → 以子进程调用
 *       nasm -f bin -o out.bin in.asm
 * 其中 in.asm 首行自动补 `bits 32|64`，因此同一个发行版二进制覆盖 32/64 位目标。
 * 全过程无外部依赖（不要求用户安装 nasm），进程退出时清理临时文件。 */

static char g_dir[1024];
static char g_exe[1024];
static char g_log[1024];
static char g_in[1024];
static char g_out[1024];
static int g_state; /* 0=未尝试 1=可用 -1=不可用 */
static bool g_atexit;
static unsigned g_seq; /* 临时目标文件序号 */

static void put_err(char *err, size_t errcap, const char *msg) {
    if (err && errcap) snprintf(err, errcap, "%s", msg);
}

static const char *tmp_root(void) {
#ifdef _WIN32
    static char buf[1024];
    const char *t = getenv("TEMP");
    if (t && t[0]) return t;
    if (GetTempPathA((DWORD)sizeof(buf), buf) == 0) return ".";
    return buf;
#else
    const char *t = getenv("TMPDIR");
    return (t && t[0]) ? t : "/tmp";
#endif
}

static unsigned long proc_id(void) {
#ifdef _WIN32
    return (unsigned long)GetCurrentProcessId();
#else
    return (unsigned long)getpid();
#endif
}

static void path_join(char *dst, size_t cap, const char *dir, const char *name) {
    size_t n = strlen(dir);
    bool sep = n > 0 && (dir[n - 1] == '/' || dir[n - 1] == '\\');
#ifdef _WIN32
    const char *s = "\\";
#else
    const char *s = "/";
#endif
    snprintf(dst, cap, "%s%s%s", dir, sep ? "" : s, name);
}

static bool mk_dir(const char *d) {
#ifdef _WIN32
    if (_mkdir(d) == 0) return true;
#else
    if (mkdir(d, 0700) == 0) return true;
#endif
    return errno == EEXIST;
}

static int b64_val(int ch) {
    if (ch >= 'A' && ch <= 'Z') return ch - 'A';
    if (ch >= 'a' && ch <= 'z') return ch - 'a' + 26;
    if (ch >= '0' && ch <= '9') return ch - '0' + 52;
    if (ch == '+') return 62;
    if (ch == '/') return 63;
    return -1;
}

static unsigned char *b64_decode(const char *s, size_t n, size_t *out_len) {
    unsigned char *out = (unsigned char *)malloc(n / 4 * 3 + 4);
    size_t k = 0, i;
    unsigned acc = 0;
    int bits = 0;
    if (!out) return NULL;
    for (i = 0; i < n; i++) {
        int v = b64_val((unsigned char)s[i]);
        if (v < 0) continue; /* '=' 与空白忽略 */
        acc = (acc << 6) | (unsigned)v;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out[k++] = (unsigned char)((acc >> bits) & 0xFFu);
        }
    }
    *out_len = k;
    return out;
}

static bool write_bytes(const char *path, const void *data, size_t n) {
    FILE *f = fopen(path, "wb");
    if (!f) return false;
    if (n && fwrite(data, 1, n, f) != n) {
        fclose(f);
        return false;
    }
    fclose(f);
    return true;
}

static bool read_bytes(const char *path, uint8_t **out, uint32_t *out_len) {
    FILE *f = fopen(path, "rb");
    long n;
    uint8_t *p;
    if (!f) return false;
    if (fseek(f, 0, SEEK_END) != 0 || (n = ftell(f)) < 0 || fseek(f, 0, SEEK_SET) != 0) {
        fclose(f);
        return false;
    }
    p = (uint8_t *)malloc((size_t)n ? (size_t)n : 1);
    if (!p) {
        fclose(f);
        return false;
    }
    if (n > 0 && fread(p, 1, (size_t)n, f) != (size_t)n) {
        free(p);
        fclose(f);
        return false;
    }
    fclose(f);
    *out = p;
    *out_len = (uint32_t)n;
    return true;
}

static void read_log(const char *log, char *err, size_t errcap, const char *fallback) {
    FILE *f = fopen(log, "rb");
    size_t got = 0;
    if (!f) {
        put_err(err, errcap, fallback);
        return;
    }
    if (errcap > 1) got = fread(err, 1, errcap - 1, f);
    fclose(f);
    err[got] = '\0';
    while (got > 0 && (err[got - 1] == '\n' || err[got - 1] == '\r' || err[got - 1] == ' ')) err[--got] = '\0';
    if (got == 0) put_err(err, errcap, fallback);
}

/* 以子进程执行 exe，argv[0] 由本函数填充；stdout/stderr 重定向到 log。
 * 返回 0 表示退出码为 0。 */
static int run_argv(const char *exe, const char *const *tools_argv, int argc, const char *log) {
#ifdef _WIN32
    char cmdline[4096];
    size_t len = 0;
    STARTUPINFOA si;
    PROCESS_INFORMATION pi;
    SECURITY_ATTRIBUTES sa;
    HANDLE hlog;
    DWORD code = 1;
    int i;

    len += (size_t)snprintf(cmdline + len, sizeof(cmdline) - len, "\"%s\"", exe);
    for (i = 1; i < argc && len + 4 < sizeof(cmdline); i++) {
        len += (size_t)snprintf(cmdline + len, sizeof(cmdline) - len, " \"%s\"", tools_argv[i]);
    }
    /* 日志句柄必须可继承，否则子进程拿到的 stdout/stderr 无效（nasm 诊断会丢失） */
    memset(&sa, 0, sizeof(sa));
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;
    hlog = CreateFileA(log, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, CREATE_ALWAYS,
                       FILE_ATTRIBUTE_NORMAL, NULL);
    memset(&si, 0, sizeof(si));
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    si.hStdOutput = hlog != INVALID_HANDLE_VALUE ? hlog : GetStdHandle(STD_OUTPUT_HANDLE);
    si.hStdError = si.hStdOutput;
    memset(&pi, 0, sizeof(pi));
    if (!CreateProcessA(NULL, cmdline, NULL, NULL, TRUE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi)) {
        if (hlog != INVALID_HANDLE_VALUE) CloseHandle(hlog);
        return -1;
    }
    WaitForSingleObject(pi.hProcess, INFINITE);
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    if (hlog != INVALID_HANDLE_VALUE) CloseHandle(hlog);
    return code == 0 ? 0 : 1;
#else
    char *args[8];
    pid_t pid;
    int st, i;
    if (argc > 7) return -1;
    args[0] = (char *)exe;
    for (i = 1; i < argc; i++) args[i] = (char *)tools_argv[i];
    args[argc] = NULL;
    pid = fork();
    if (pid < 0) return -1;
    if (pid == 0) {
        int fd = open(log, O_WRONLY | O_CREAT | O_TRUNC, 0600);
        if (fd >= 0) {
            dup2(fd, 1);
            dup2(fd, 2);
            close(fd);
        }
        execv(exe, args);
        _exit(127);
    }
    if (waitpid(pid, &st, 0) < 0) return -1;
    if (WIFEXITED(st) && WEXITSTATUS(st) == 0) return 0;
    return 1;
#endif
}

static bool ensure_extracted(char *err, size_t errcap) {
    unsigned char *bin;
    size_t blen = 0;
    char name[64];

    if (g_state > 0) return true;
    if (g_state < 0) {
        put_err(err, errcap, "内嵌 NASM 发行版不可用（本进程已判定）");
        return false;
    }
    g_state = -1;
    if (gt_nasm_b64_len == 0 || gt_nasm_b64[0] == '\0') {
        put_err(err, errcap, "当前构建未内嵌 NASM 发行版（缺少 vendor/nasm 二进制或生成步骤未执行）");
        return false;
    }
    bin = b64_decode(gt_nasm_b64, gt_nasm_b64_len, &blen);
    if (!bin || blen == 0) {
        free(bin);
        put_err(err, errcap, "内嵌 NASM 镜像解码失败");
        return false;
    }
    snprintf(name, sizeof(name), "gtc-nasm-%lu", proc_id());
    path_join(g_dir, sizeof(g_dir), tmp_root(), name);
    if (!mk_dir(g_dir)) {
        free(bin);
        put_err(err, errcap, "无法创建临时目录（内嵌 NASM 落盘失败）");
        return false;
    }
#ifdef _WIN32
    path_join(g_exe, sizeof(g_exe), g_dir, "nasm.exe");
#else
    path_join(g_exe, sizeof(g_exe), g_dir, "nasm");
#endif
    path_join(g_in, sizeof(g_in), g_dir, "gt_asm_in.asm");
    path_join(g_out, sizeof(g_out), g_dir, "gt_asm_out.bin");
    path_join(g_log, sizeof(g_log), g_dir, "gt_asm.log");
    if (!write_bytes(g_exe, bin, blen)) {
        free(bin);
        put_err(err, errcap, "无法写出内嵌 NASM 可执行文件");
        return false;
    }
    free(bin);
#ifndef _WIN32
    chmod(g_exe, 0755);
#endif
    if (!g_atexit) {
        atexit(gt_nasm_cleanup);
        g_atexit = true;
    }
    g_state = 1;
    return true;
}

static void rm_file(const char *path) {
    if (!path[0]) return;
#ifdef _WIN32
    DeleteFileA(path);
#else
    unlink(path);
#endif
}

void gt_nasm_cleanup(void) {
    if (g_state <= 0) return;
    rm_file(g_exe);
    rm_file(g_in);
    rm_file(g_out);
    rm_file(g_log);
#ifdef _WIN32
    RemoveDirectoryA(g_dir);
#else
    rmdir(g_dir);
#endif
    g_state = -1;
}

bool gt_nasm_embedded_ready(char *err, size_t errcap) { return ensure_extracted(err, errcap); }

const char *gt_nasm_embedded_path(void) { return g_state > 0 ? g_exe : NULL; }

bool gt_nasm_embedded_version(char *out, size_t cap) {
    static const char *ver_argv[] = {"nasm", "-v", NULL};
    char msg[512];
    FILE *f;
    if (!out || cap == 0) return false;
    out[0] = '\0';
    if (!ensure_extracted(msg, sizeof(msg))) return false;
    if (run_argv(g_exe, ver_argv, 2, g_log) != 0) return false;
    f = fopen(g_log, "rb");
    if (!f) return false;
    if (!fgets(out, (int)cap, f)) {
        fclose(f);
        out[0] = '\0';
        return false;
    }
    fclose(f);
    {
        size_t n = strlen(out);
        while (n > 0 && (out[n - 1] == '\n' || out[n - 1] == '\r')) out[--n] = '\0';
    }
    return out[0] != '\0';
}

/* 用内嵌 NASM 汇编：首行补 bits 指令后执行 `nasm -f bin`。 */
static bool assemble_embedded(const char *src, int bits, uint8_t **out, uint32_t *out_len, char *err,
                              size_t errcap) {
    static const char *asm_argv[] = {"nasm", "-f", "bin", "-o", NULL, NULL};
    char *text;
    size_t n;
    char msg[512];
    const char *argv[6];

    if (!src || !*src) {
        put_err(err, errcap, "汇编源为空");
        return false;
    }
    if (bits != 32 && bits != 64) {
        put_err(err, errcap, "内嵌 NASM 仅支持 32/64 位目标");
        return false;
    }
    if (!ensure_extracted(msg, sizeof(msg))) {
        put_err(err, errcap, msg);
        return false;
    }
    n = strlen(src) + 32;
    text = (char *)malloc(n);
    if (!text) {
        put_err(err, errcap, "内存不足");
        return false;
    }
    snprintf(text, n, "bits %d\n%s\n", bits, src);
    if (!write_bytes(g_in, text, strlen(text))) {
        free(text);
        put_err(err, errcap, "无法写出汇编输入文件");
        return false;
    }
    free(text);
    rm_file(g_out);
    argv[0] = asm_argv[0];
    argv[1] = asm_argv[1];
    argv[2] = asm_argv[2];
    argv[3] = asm_argv[3];
    argv[4] = g_out;
    argv[5] = g_in;
    {
        int rc = run_argv(g_exe, argv, 6, g_log);
        if (rc < 0) {
            put_err(err, errcap, "无法启动内嵌 NASM 进程");
            return false;
        }
        if (rc != 0) {
            read_log(g_log, err, errcap, "内嵌 NASM 汇编失败（无诊断输出）");
            return false;
        }
    }
    if (!read_bytes(g_out, out, out_len)) {
        put_err(err, errcap, "内嵌 NASM 未产出目标字节");
        return false;
    }
    return true;
}

bool gt_nasm_assemble(const char *src, int bits, uint8_t **out, uint32_t *out_len, char *err, size_t errcap) {
    if (err && errcap) err[0] = '\0';
    return assemble_embedded(src, bits, out, out_len, err, errcap);
}

/* 汇编为目标格式的对象文件（-f win64/win32/elf64/elf32），返回临时文件路径。 */
char *gt_nasm_assemble_to_file(const char *src, const char *fmt, char *err, size_t errcap) {
    const char *argv[6];
    char msg[512];
    char *text;
    char *path;
    int rc;

    if (err && errcap) err[0] = '\0';
    if (!src || !*src || !fmt || !*fmt) {
        put_err(err, errcap, "汇编源或输出格式为空");
        return NULL;
    }
    if (!ensure_extracted(msg, sizeof(msg))) {
        put_err(err, errcap, msg);
        return NULL;
    }
    text = (char *)malloc(strlen(src) + 8);
    path = (char *)malloc(strlen(g_dir) + 40);
    if (!text || !path) {
        free(text);
        free(path);
        put_err(err, errcap, "内存不足");
        return NULL;
    }
    snprintf(text, strlen(src) + 8, "%s\n", src);
    snprintf(path, strlen(g_dir) + 40, "%s%sobj_%u.obj", g_dir,
#ifdef _WIN32
             "\\",
#else
             "/",
#endif
             (unsigned)++g_seq);
    if (!write_bytes(g_in, text, strlen(text))) {
        free(text);
        free(path);
        put_err(err, errcap, "无法写出汇编输入文件");
        return NULL;
    }
    free(text);
    rm_file(path);
    argv[0] = "nasm";
    argv[1] = "-f";
    argv[2] = fmt;
    argv[3] = "-o";
    argv[4] = path;
    argv[5] = g_in;
    rc = run_argv(g_exe, argv, 6, g_log);
    if (rc < 0) {
        put_err(err, errcap, "无法启动内嵌 NASM 进程");
        free(path);
        return NULL;
    }
    if (rc != 0) {
        read_log(g_log, err, errcap, "内嵌 NASM 汇编失败（无诊断输出）");
        free(path);
        return NULL;
    }
    return path;
}


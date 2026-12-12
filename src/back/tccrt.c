#include "gt_tcc.h"

#ifdef _WIN32
#include <direct.h>
#include <process.h>
#include <windows.h>
#else
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

/* 构建期由 tools/gen_blob 生成：四份 TCC 可执行文件 + tccdefs.h */
#ifdef GT_EMBED_TCC
extern const unsigned char gt_tcc_bin_0[];
extern const unsigned int gt_tcc_bin_0_len;
extern const unsigned char gt_tcc_bin_1[];
extern const unsigned int gt_tcc_bin_1_len;
extern const unsigned char gt_tcc_bin_2[];
extern const unsigned int gt_tcc_bin_2_len;
extern const unsigned char gt_tcc_bin_3[];
extern const unsigned int gt_tcc_bin_3_len;
extern const unsigned char gt_tcc_defs[];
extern const unsigned int gt_tcc_defs_len;
#else
static const unsigned char gt_tcc_bin_0[1] = {0};
static const unsigned int gt_tcc_bin_0_len = 0;
static const unsigned char gt_tcc_bin_1[1] = {0};
static const unsigned int gt_tcc_bin_1_len = 0;
static const unsigned char gt_tcc_bin_2[1] = {0};
static const unsigned int gt_tcc_bin_2_len = 0;
static const unsigned char gt_tcc_bin_3[1] = {0};
static const unsigned int gt_tcc_bin_3_len = 0;
static const unsigned char gt_tcc_defs[1] = {0};
static const unsigned int gt_tcc_defs_len = 0;
#endif

typedef struct Blob {
    const unsigned char *data;
    unsigned int len;
} Blob;

static Blob blob_for(const char *target_id) {
    Blob b;
    b.data = NULL;
    b.len = 0;
    if (!target_id) return b;
    if (strcmp(target_id, "x86_64-win64") == 0) {
        b.data = gt_tcc_bin_0;
        b.len = gt_tcc_bin_0_len;
    } else if (strcmp(target_id, "i686-win32") == 0) {
        b.data = gt_tcc_bin_1;
        b.len = gt_tcc_bin_1_len;
    } else if (strcmp(target_id, "x86_64-linux") == 0) {
        b.data = gt_tcc_bin_2;
        b.len = gt_tcc_bin_2_len;
    } else if (strcmp(target_id, "i686-linux") == 0) {
        b.data = gt_tcc_bin_3;
        b.len = gt_tcc_bin_3_len;
    }
    return b;
}

bool gt_tcc_backend_available(void) {
    return gt_tcc_bin_0_len > 0 && gt_tcc_bin_1_len > 0 && gt_tcc_bin_2_len > 0 && gt_tcc_bin_3_len > 0 &&
           gt_tcc_defs_len > 0;
}

static void mkdir_p(const char *path) {
#ifdef _WIN32
    _mkdir(path);
#else
    mkdir(path, 0700);
#endif
}

static unsigned long cur_pid(void) {
#ifdef _WIN32
    return (unsigned long)_getpid();
#else
    return (unsigned long)getpid();
#endif
}

static bool write_file(const char *path, const void *data, size_t len) {
    FILE *f = fopen(path, "wb");
    size_t n;
    if (!f) return false;
    n = len ? fwrite(data, 1, len, f) : 0;
    fclose(f);
    return n == len;
}

static bool file_matches(const char *path, const void *data, size_t len) {
    FILE *f = fopen(path, "rb");
    long n;
    int ok = 0;
    if (!f) return false;
    fseek(f, 0, SEEK_END);
    n = ftell(f);
    if (n == (long)len) ok = 1;
    fclose(f);
    (void)data;
    return ok;
}

static const char *temp_root(void) {
    const char *t = getenv("GT_TCC_TMP");
    if (t && *t) return t;
#ifdef _WIN32
    t = getenv("TEMP");
    if (!t || !*t) t = getenv("TMP");
#else
    t = getenv("TMPDIR");
#endif
    if (!t || !*t) t = ".";
    return t;
}

static void norm_path(char *p) {
#ifdef _WIN32
    while (*p) {
        if (*p == '/') *p = '\\';
        p++;
    }
#else
    (void)p;
#endif
}

static int run_process(char *const argv[]) {
#ifdef _WIN32
    char cmd[4600];
    STARTUPINFOA si;
    PROCESS_INFORMATION pi;
    DWORD code = 1;
    size_t i = 0;
    int k;
    cmd[0] = '\0';
    for (k = 0; argv[k]; k++) {
        const char *p = argv[k];
        if (i + 4 >= sizeof(cmd)) break;
        if (k) cmd[i++] = ' ';
        cmd[i++] = '"';
        while (*p && i + 3 < sizeof(cmd)) cmd[i++] = *p++;
        cmd[i++] = '"';
    }
    cmd[i] = '\0';
    memset(&si, 0, sizeof(si));
    si.cb = sizeof(si);
    memset(&pi, 0, sizeof(pi));
    if (!CreateProcessA(NULL, cmd, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi)) return -1;
    WaitForSingleObject(pi.hProcess, INFINITE);
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    return (int)code;
#else
    pid_t pid;
    int status = 1;
    pid = fork();
    if (pid < 0) return -1;
    if (pid == 0) {
        execv(argv[0], argv);
        _exit(127);
    }
    if (waitpid(pid, &status, 0) < 0) return -1;
    if (WIFEXITED(status)) return WEXITSTATUS(status);
    return 1;
#endif
}

char *gt_tcc_compile_obj(const char *c_src, const char *target_id, char *err, size_t errcap) {
    Blob bin = blob_for(target_id);
    char dir[512];
    char incdir[512];
    char expath[512];
    char defpath[512];
    char cpath[512];
    char opath[512];
    char incarg[1100];
    char *argv[8];
    char *result;
    int rc;
    if (!gt_tcc_backend_available() || !bin.data || bin.len == 0) {
        if (err && errcap) snprintf(err, errcap, "内嵌 TCC 不可用（构建时未生成 tcc_blob.c）\n");
        return NULL;
    }
    snprintf(dir, sizeof(dir), "%s/gtc_cb_%lu", temp_root(), cur_pid());
    mkdir_p(dir);
    snprintf(incdir, sizeof(incdir), "%s/include", dir);
    mkdir_p(incdir);
#ifdef _WIN32
    snprintf(expath, sizeof(expath), "%s/tcc.exe", dir);
#else
    snprintf(expath, sizeof(expath), "%s/tcc", dir);
#endif
    snprintf(defpath, sizeof(defpath), "%s/tccdefs.h", incdir);
    snprintf(cpath, sizeof(cpath), "%s/prog.c", dir);
    snprintf(opath, sizeof(opath), "%s/prog.o", dir);

    if (!file_matches(expath, bin.data, bin.len)) {
        if (!write_file(expath, bin.data, bin.len)) {
            if (err && errcap) snprintf(err, errcap, "无法写入临时 TCC: %s\n", expath);
            return NULL;
        }
#ifndef _WIN32
        chmod(expath, 0700);
#endif
    }
    if (!write_file(defpath, gt_tcc_defs, gt_tcc_defs_len)) {
        if (err && errcap) snprintf(err, errcap, "无法写入 tccdefs.h\n");
        return NULL;
    }
    if (!write_file(cpath, c_src, strlen(c_src))) {
        if (err && errcap) snprintf(err, errcap, "无法写入临时 C 源码\n");
        return NULL;
    }
    remove(opath);
    norm_path(dir);
    norm_path(incdir);
    norm_path(expath);
    norm_path(defpath);
    norm_path(cpath);
    norm_path(opath);
    snprintf(incarg, sizeof(incarg), "-I%s", incdir);
    argv[0] = expath;
    argv[1] = incarg;
    argv[2] = "-c";
    argv[3] = cpath;
    argv[4] = "-o";
    argv[5] = opath;
    argv[6] = NULL;
    rc = run_process(argv);
    if (rc != 0) {
        if (err && errcap) snprintf(err, errcap, "内嵌 TCC 编译失败（rc=%d）: %s\n", rc, cpath);
        return NULL;
    }
    {
        FILE *f = fopen(opath, "rb");
        if (!f) {
            if (err && errcap) snprintf(err, errcap, "内嵌 TCC 未生成目标文件\n");
            return NULL;
        }
        fclose(f);
    }
    result = gt_xstrdup(opath);
    if (!getenv("GT_KEEP_TMP")) {
        remove(cpath);
    }
    return result;
}

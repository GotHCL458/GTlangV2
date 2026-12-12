#include "gt_abi.h"
#include "gt_cc.h"
#include "gt_common.h"
#include "gt_front.h"

#define GT_IO_ADAPT 1
#include "gt_encoding.h"
#include "gt_diag.h"
#include "gt_ir.h"
#include "gt_nasm.h"
#include "gt_obj.h"
#include "gt_platform.h"

static int read_file(const char *path, char **out) {
    FILE *f = fopen(path, "rb");
    long n;
    char *p;
    if (!f) return -1;
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        return -1;
    }
    n = ftell(f);
    if (n < 0) {
        fclose(f);
        return -1;
    }
    if (fseek(f, 0, SEEK_SET) != 0) {
        fclose(f);
        return -1;
    }
    p = (char *)gt_xmalloc((size_t)n + 1);
    if (n > 0 && fread(p, 1, (size_t)n, f) != (size_t)n) {
        free(p);
        fclose(f);
        return -1;
    }
    p[n] = '\0';
    fclose(f);
    *out = p;
    return 0;
}

static int cmd_targets(void) {
    gt_platform_print_targets(stdout);
    return 0;
}

static const char *output_kind(const char *target);

static int cmd_doctor(void) {
    char ver[256];
    char err[256];
    gt_platform_print_doctor(stdout);
    if (gt_nasm_embedded_version(ver, sizeof(ver))) {
        printf("  nasm          : 内嵌发行版 %s（%s）\n", ver, gt_nasm_embedded_path() ? gt_nasm_embedded_path() : "-");
    } else {
        printf("  nasm          : 不可用（%s）\n",
               gt_nasm_embedded_ready(err, sizeof(err)) ? "未内嵌" : err);
    }
    return 0;
}

static int cmd_asm(int argc, char **argv) {
    const char *in = NULL;
    const char *out = NULL;
    int bits = 64;
    char *src = NULL;
    uint8_t *code = NULL;
    uint32_t len = 0;
    char err[2048];
    FILE *f;
    int i;

    for (i = 0; i < argc; i++) {
        if (strcmp(argv[i], "-o") == 0 && i + 1 < argc) {
            out = argv[++i];
        } else if (strncmp(argv[i], "--bits=", 7) == 0) {
            bits = atoi(argv[i] + 7);
        } else if (!in && argv[i][0] != '-') {
            in = argv[i];
        }
    }
    if (!in || !out) {
        gt_diag(GT_DIAG_ERROR, "asm: 用法: gtc asm <file.asm> -o <out.bin> [--bits=32|64]");
        return 2;
    }
    if (bits != 32 && bits != 64) {
        gt_diag(GT_DIAG_ERROR, "asm: --bits 只支持 32 或 64");
        return 2;
    }
    if (read_file(in, &src) != 0) {
        gt_diag(GT_DIAG_ERROR, "asm: 无法读取 %s", in);
        return 1;
    }
    err[0] = '\0';
    if (!gt_nasm_assemble(src, bits, &code, &len, err, sizeof(err))) {
        free(src);
        gt_diag(GT_DIAG_ERROR, "asm: 汇编失败\n%s", err[0] ? err : "(no diagnostics)");
        return 1;
    }
    free(src);
    f = fopen(out, "wb");
    if (!f || (len && fwrite(code, 1, len, f) != len)) {
        if (f) fclose(f);
        free(code);
        gt_diag(GT_DIAG_ERROR, "asm: 无法写入 %s", out);
        return 1;
    }
    fclose(f);
    free(code);
    printf("gtc: %s 已生成（%d 位机器码 %u 字节，内嵌 NASM 发行版）\n", out, bits, (unsigned)len);
    return 0;
}

static int cmd_cc(int argc, char **argv) {
    const char *in = NULL;
    const char *out = NULL;
    bool obj_only = false;
    char outbuf[512];
    char err[4096];
    char *src = NULL;
    int i;

    for (i = 0; i < argc; i++) {
        if (strcmp(argv[i], "-o") == 0 && i + 1 < argc) {
            out = argv[++i];
        } else if (strcmp(argv[i], "-c") == 0) {
            obj_only = true;
        } else if (!in) {
            in = argv[i];
        }
    }
    if (!in) {
        gt_diag(GT_DIAG_ERROR, "cc: 缺少输入文件。用法: gtc cc [-c] <file.c> [-o <out>]");
        return 2;
    }
    if (!gt_cc_available()) {
        gt_diag(GT_DIAG_ERROR, "cc: 当前构建未内嵌 libtcc（使用 -DGT_HAVE_TCC 构建）");
        return 1;
    }
    if (out) {
        snprintf(outbuf, sizeof(outbuf), "%s", out);
    } else {
        const char *dot = strrchr(in, '.');
        const GtPlatform *pf = gt_platform();
        size_t n = dot ? (size_t)(dot - in) : strlen(in);
        if (n >= sizeof(outbuf) - 8) n = sizeof(outbuf) - 8;
        memcpy(outbuf, in, n);
        outbuf[n] = '\0';
        strncat(outbuf, obj_only ? ".o" : pf->exe_suffix, sizeof(outbuf) - strlen(outbuf) - 1);
    }
    if (read_file(in, &src) != 0) {
        gt_diag(GT_DIAG_ERROR, "cc: 无法读取 %s", in);
        return 1;
    }
    {
        int rc = obj_only ? gt_cc_compile_object(src, outbuf, err, sizeof(err))
                          : gt_cc_compile(src, outbuf, err, sizeof(err));
        if (rc != 0) {
            gt_diag(GT_DIAG_ERROR, "cc: 编译失败\n%s", err[0] ? err : "(no diagnostics)");
            free(src);
            return 1;
        }
    }
    free(src);
    printf("gtc: cc 成功 -> %s\n", outbuf);
    return 0;
}

static int cmd_build(int argc, char **argv) {
    const char *in = NULL;
    const char *out = NULL;
    const char *target = NULL;
    char err[1024];
    char *src = NULL;
    int i;

    for (i = 0; i < argc; i++) {
        if (strcmp(argv[i], "-o") == 0 && i + 1 < argc) {
            out = argv[++i];
        } else if (strncmp(argv[i], "--target=", 9) == 0) {
            target = argv[i] + 9;
        } else if (!in && argv[i][0] != '-') {
            in = argv[i];
        }
    }
    if (!in || !out) {
        gt_diag(GT_DIAG_ERROR, "build: 用法: gtc build <src.gt> -o <out> [--target=<id>]");
        return 2;
    }
    if (read_file(in, &src) != 0) {
        gt_diag(GT_DIAG_ERROR, "build: 无法读取 %s", in);
        return 1;
    }
    {
        int ierr = 0;
        char *merged = gt_front_expand_imports(in, src, &ierr);
        if (!merged) {
            free(src);
            return 1;
        }
        free(src);
        src = merged;
    }
    err[0] = '\0';
    if (gt_front_build_source(in, src, target, out, err, sizeof(err)) != 0) {
        free(src);
        gt_diag(GT_DIAG_ERROR, "build: 编译失败\n%s", err[0] ? err : "(no diagnostics)");
        return 1;
    }
    free(src);
    {
        const char *tid = target ? target : gt_platform()->host_target;
        const char *entry = strstr(tid, "win") ? "__gt_start" : "_start";
        printf("gtc: %s 已生成（%s，入口 %s）\n", out, output_kind(target), entry);
    }
    return 0;
}

static int cmd_check(int argc, char **argv) {
    const char *in = NULL;
    char *src = NULL;
    int i, errors;

    for (i = 0; i < argc; i++) {
        if (!in && argv[i][0] != '-') {
            in = argv[i];
            break;
        }
    }
    if (!in) {
        gt_diag(GT_DIAG_ERROR, "check: 用法: gtc check <src.gt>");
        return 2;
    }
    if (read_file(in, &src) != 0) {
        gt_diag(GT_DIAG_ERROR, "check: 无法读取 %s", in);
        return 1;
    }
    {
        int ierr = 0;
        char *merged = gt_front_expand_imports(in, src, &ierr);
        if (!merged) {
            free(src);
            return 1;
        }
        free(src);
        src = merged;
    }
    errors = gt_front_check_source(in, src);
    free(src);
    if (errors != 0) {
        gt_diag(GT_DIAG_ERROR, "check: %s 有 %d 个错误", in, errors);
        return 1;
    }
    printf("gtc: %s 检查通过（词法/语法/类型/LIR 校验）\n", in);
    return 0;
}

static int cmd_inspect(int argc, char **argv) {
    const char *path = NULL;
    char err[512];
    int i;
    for (i = 0; i < argc; i++) {
        if (argv[i][0] != '-') {
            path = argv[i];
            break;
        }
    }
    if (!path) {
        gt_diag(GT_DIAG_ERROR, "inspect: 缺少文件。用法: gtc inspect <obj|exe>");
        return 2;
    }
    err[0] = '\0';
    if (gt_inspect_file(path, stdout, err, sizeof(err)) != 0) {
        gt_diag(GT_DIAG_ERROR, "inspect: %s", err[0] ? err : "解析失败");
        return 1;
    }
    return 0;
}

static const char *output_kind(const char *target) {
    const GtAbi *abi = gt_abi_for_target(target ? target : gt_platform()->host_target);
    bool linux = (abi->kind == GT_ABI_SYSV64 || abi->kind == GT_ABI_SYSV32);
    if (abi->bits == 32) return linux ? "静态 ELF32" : "PE32";
    return linux ? "静态 ELF64" : "PE32+";
}

static int cmd_link(int argc, char **argv) {
    const char *inputs[64];
    int ninputs = 0;
    const char *out = NULL;
    const char *target = NULL;
    const char *entry = "main";
    char err[1024];
    GtObject *obj;
    const GtAbi *abi;
    bool is_linux;
    int i, rc;

    for (i = 0; i < argc; i++) {
        if (strcmp(argv[i], "-o") == 0 && i + 1 < argc) {
            out = argv[++i];
        } else if (strncmp(argv[i], "--target=", 9) == 0) {
            target = argv[i] + 9;
        } else if (strncmp(argv[i], "--entry=", 8) == 0) {
            entry = argv[i] + 8;
        } else if (argv[i][0] != '-' && ninputs < (int)(sizeof(inputs) / sizeof(inputs[0]))) {
            inputs[ninputs++] = argv[i];
        }
    }
    if (ninputs == 0 || !out) {
        gt_diag(GT_DIAG_ERROR, "link: 用法: gtc link <a.o> [b.o ...] -o <out> [--target=<id>] [--entry=<sym>]");
        return 2;
    }
    err[0] = '\0';
    obj = gt_obj_read(inputs[0], err, sizeof(err));
    if (!obj) {
        gt_diag(GT_DIAG_ERROR, "link: %s", err[0] ? err : "无法读取目标文件");
        return 1;
    }
    for (i = 1; i < ninputs; i++) {
        GtObject *src = gt_obj_read(inputs[i], err, sizeof(err));
        if (!src) {
            gt_diag(GT_DIAG_ERROR, "link: %s", err[0] ? err : "无法读取目标文件");
            gt_obj_free(obj);
            return 1;
        }
        if (gt_obj_merge(obj, src, err, sizeof(err)) != 0) {
            gt_diag(GT_DIAG_ERROR, "link: 合并失败: %s", err[0] ? err : "?");
            gt_obj_free(src);
            gt_obj_free(obj);
            return 1;
        }
        gt_obj_free(src);
    }

    abi = gt_abi_for_target(target ? target : gt_platform()->host_target);
    is_linux = (abi->kind == GT_ABI_SYSV64 || abi->kind == GT_ABI_SYSV32);
    if (abi->bits == 32) {
        rc = is_linux ? gt_elf_link32(obj, out, entry, err, sizeof(err))
                      : gt_pe_link32(obj, out, entry, err, sizeof(err));
    } else {
        rc = is_linux ? gt_elf_link(obj, out, entry, err, sizeof(err))
                      : gt_pe_link(obj, out, entry, err, sizeof(err));
    }
    gt_obj_free(obj);
    if (rc != 0) {
        gt_diag(GT_DIAG_ERROR, "link: 链接失败: %s", err[0] ? err : "?");
        return 1;
    }
    printf("gtc: %s 已生成（%s，入口 %s，%d 个输入）\n", out, output_kind(target), entry, ninputs);
    return 0;
}

static int gt_run(int argc, char **argv) {
    const char *cmd;
    if (argc < 2) {
        gt_platform_print_help(stdout);
        return 0;
    }
    cmd = argv[1];
    if (strcmp(cmd, "--version") == 0 || strcmp(cmd, "-V") == 0) {
        printf("%s\n", gt_platform_version_line());
        return 0;
    }
    if (strcmp(cmd, "help") == 0 || strcmp(cmd, "--help") == 0 || strcmp(cmd, "-h") == 0) {
        gt_platform_print_help(stdout);
        return 0;
    }
    if (strcmp(cmd, "targets") == 0) return cmd_targets();
    if (strcmp(cmd, "doctor") == 0) return cmd_doctor();
    if (strcmp(cmd, "cc") == 0) return cmd_cc(argc - 2, argv + 2);
    if (strcmp(cmd, "asm") == 0) return cmd_asm(argc - 2, argv + 2);
    if (strcmp(cmd, "build") == 0) return cmd_build(argc - 2, argv + 2);
    if (strcmp(cmd, "check") == 0) return cmd_check(argc - 2, argv + 2);
    if (strcmp(cmd, "inspect") == 0) return cmd_inspect(argc - 2, argv + 2);
    if (strcmp(cmd, "link") == 0) return cmd_link(argc - 2, argv + 2);

    gt_diag(GT_DIAG_ERROR, "未知命令: %s", cmd);
    gt_platform_print_help(stderr);
    return 2;
}

int main(int argc, char **argv) {
    double t0, age;
    int rc;
    gt_out_init();
    t0 = gt_now_ms();
    age = gt_process_age_ms();
    rc = gt_run(argc, argv);
    if (getenv("GT_TRACE")) {
        fprintf(stderr, "[gtc trace] 进程创建→当前≈%.1f ms, 本进程代码耗时 %.1f ms, rc=%d\n", age,
                gt_now_ms() - t0, rc);
    }
    return rc;
}

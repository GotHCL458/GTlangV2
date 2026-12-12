#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* 把四个 TCC 可执行文件与 tccdefs.h 生成为 C 字节数组。
 * usage: gen_blob <out.c> <bin0> <bin1> <bin2> <bin3> <tccdefs.h> */

static unsigned char *read_all(const char *path, unsigned long *out_len) {
    FILE *f = fopen(path, "rb");
    unsigned char *buf;
    long n;
    if (!f) {
        *out_len = 0;
        return NULL;
    }
    fseek(f, 0, SEEK_END);
    n = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (n < 0) n = 0;
    buf = (unsigned char *)malloc((size_t)n ? (size_t)n : 1);
    if (n > 0 && fread(buf, 1, (size_t)n, f) != (size_t)n) {
        fclose(f);
        free(buf);
        *out_len = 0;
        return NULL;
    }
    fclose(f);
    *out_len = (unsigned long)n;
    return buf;
}

static void emit_array(FILE *o, const char *name, const char *path) {
    unsigned long len = 0;
    unsigned char *data = read_all(path, &len);
    unsigned long i;
    fprintf(o, "const unsigned char %s[] = {", name);
    if (!data || len == 0) {
        fprintf(o, "0");
    } else {
        for (i = 0; i < len; i++) {
            if (i % 20 == 0) fprintf(o, "\n");
            fprintf(o, "%u,", (unsigned)data[i]);
        }
    }
    fprintf(o, "\n};\nconst unsigned int %s_len = %luu;\n\n", name, len);
    if (data) free(data);
}

int main(int argc, char **argv) {
    FILE *o;
    if (argc != 7) {
        fprintf(stderr, "usage: gen_blob <out.c> <bin0> <bin1> <bin2> <bin3> <tccdefs.h>\n");
        return 2;
    }
    o = fopen(argv[1], "w");
    if (!o) {
        fprintf(stderr, "cannot write %s\n", argv[1]);
        return 1;
    }
    fprintf(o, "/* generated: embedded TCC compilers (do not edit) */\n");
    emit_array(o, "gt_tcc_bin_0", argv[2]);
    emit_array(o, "gt_tcc_bin_1", argv[3]);
    emit_array(o, "gt_tcc_bin_2", argv[4]);
    emit_array(o, "gt_tcc_bin_3", argv[5]);
    emit_array(o, "gt_tcc_defs", argv[6]);
    fclose(o);
    return 0;
}

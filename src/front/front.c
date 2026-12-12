#include "gt_front.h"

#include "gt_abi.h"
#include "gt_cgen.h"
#include "gt_codegen.h"
#include "gt_diag.h"
#include "gt_ir.h"
#include "gt_obj.h"
#include "gt_platform.h"
#include "gt_tcc.h"

static void free_funcs(GtFunc **funcs, uint32_t n) {
    uint32_t i;
    if (!funcs) return;
    for (i = 0; i < n; i++) gt_func_free(funcs[i]);
    free(funcs);
}

static bool has_main(GtFunc **funcs, uint32_t n) {
    uint32_t i;
    for (i = 0; i < n; i++) {
        if (strcmp(funcs[i]->name, "main") == 0) return true;
    }
    return false;
}

/* 把字符串字面量写进 .rdata 并登记符号（LIR 里的 GT_OP_ADDR 已引用同名符号） */
static void add_string_literals(GtObject *obj) {
    uint32_t i, n = gt_front_string_count();
    int sec = -1;
    if (!n) return;
    for (i = 0; i < obj->nsections; i++) {
        if (strcmp(obj->sections[i].name, ".rdata") == 0) sec = (int)i;
    }
    if (sec < 0) {
        uint32_t s = gt_obj_add_section(obj, ".rdata", GT_SEC_RDONLY, 1);
        if (s == (uint32_t)-1) return;
        sec = (int)s;
    }
    for (i = 0; i < n; i++) {
        const GtStrLit *lit = gt_front_string_at(i);
        uint32_t off;
        if (!lit) continue;
        off = gt_obj_reserve(obj, (uint32_t)sec, lit->len + 1);
        gt_obj_write_bytes(obj, (uint32_t)sec, off, lit->data, lit->len);
        gt_obj_write_bytes(obj, (uint32_t)sec, off + lit->len, "", 1);
        gt_obj_add_symbol(obj, lit->name, GT_SYM_LOCAL, (uint32_t)sec, off, NULL);
    }
}

int gt_front_check_source(const char *name, const char *src) {
    int errors = 0;
    uint32_t n = 0, i;
    GtFunc **funcs = gt_front_lower_source(name, src, &n, &errors);

    if (!funcs) return errors ? errors : 1;
    for (i = 0; i < n; i++) {
        GtVerifyError verr;
        if (!gt_ir_verify(funcs[i], &verr)) {
            gt_diag(GT_DIAG_ERROR, "%s: 函数 `%s` 的 LIR 校验失败：%s", name ? name : "<source>", funcs[i]->name,
                    verr.msg);
            errors++;
        }
    }
    free_funcs(funcs, n);
    return errors;
}

int gt_front_build_source(const char *name, const char *src, const char *target_id, const char *out_path,
                          char *err, size_t errcap) {
    int errors = 0;
    uint32_t n = 0, i;
    GtFunc **funcs = gt_front_lower_source(name, src, &n, &errors);
    const GtAbi *abi;
    bool win, is_linux, bits32;
    GtObject *obj;
    const char *entry;
    int rc;

    if (!funcs) {
        if (err && errcap) snprintf(err, errcap, "前端错误（%d 个）\n", errors);
        return -1;
    }
    if (!has_main(funcs, n)) {
        gt_diag(GT_DIAG_ERROR, "%s:1:1: E102: 缺少入口函数 `main`", name ? name : "<source>");
        free_funcs(funcs, n);
        if (err && errcap) snprintf(err, errcap, "缺少入口函数 main\n");
        return -1;
    }
    abi = gt_abi_for_target(target_id ? target_id : gt_platform()->host_target);
    win = (abi->kind == GT_ABI_WIN64 || abi->kind == GT_ABI_WIN32);
    is_linux = !win;
    bits32 = (abi->bits == 32);

    /* 纯 C 后端：LIR → C → 内嵌 TCC（四目标各一份）→ 自带链接器 */
    if (gt_tcc_backend_available()) {
        const char *tid = target_id ? target_id : gt_platform()->host_target;
        if (strcmp(tid, "x86_64-win64") == 0 || strcmp(tid, "i686-win32") == 0 ||
            strcmp(tid, "x86_64-linux") == 0 || strcmp(tid, "i686-linux") == 0) {
            char *csrc = gt_cgen_source((const GtFunc *const *)funcs, n, (uint8_t)abi->bits);
            char *objpath;
            if (getenv("GT_DUMP_C")) {
                FILE *df = fopen("build/generated.c", "wb");
                if (df) {
                    fwrite(csrc, 1, strlen(csrc), df);
                    fclose(df);
                }
            }
            objpath = gt_tcc_compile_obj(csrc, tid, err, errcap);
            GtObject *rt;
            gt_cgen_free(csrc);
            if (!objpath) {
                free_funcs(funcs, n);
                return -1;
            }
            obj = gt_obj_read(objpath, err, errcap);
            if (!getenv("GT_KEEP_TMP")) remove(objpath);
            free(objpath);
            free_funcs(funcs, n);
            if (!obj) return -1;
            rt = gt_obj_new();
            if (!rt) {
                gt_obj_free(obj);
                return -1;
            }
            gt_obj_add_section(rt, ".text", GT_SEC_TEXT, 16);
            gt_rt_add_exit(rt, abi);
            gt_rt_add_write(rt, abi);
            if (win) gt_rt_add_start(rt, abi, "main");
            if (gt_obj_merge(obj, rt, err, errcap) != 0) {
                gt_obj_free(rt);
                gt_obj_free(obj);
                return -1;
            }
            gt_obj_free(rt);
            entry = win ? "__gt_start" : "main";
            if (bits32) {
                rc = is_linux ? gt_elf_link32(obj, out_path, entry, err, errcap)
                              : gt_pe_link32(obj, out_path, entry, err, errcap);
            } else {
                rc = is_linux ? gt_elf_link(obj, out_path, entry, err, errcap)
                              : gt_pe_link(obj, out_path, entry, err, errcap);
            }
            gt_obj_free(obj);
            return rc;
        }
    }

    if (bits32 && gt_front_used_floats()) {
        gt_diag(GT_DIAG_ERROR, "%s:1:1: E004: 32 位目标暂不支持浮点（旧后端限制）", name ? name : "<source>");
        free_funcs(funcs, n);
        if (err && errcap) snprintf(err, errcap, "32 位目标暂不支持浮点\n");
        return -1;
    }
    for (i = 0; i < n; i++) funcs[i]->bits = (uint8_t)abi->bits;
    if (getenv("GT_DUMP_LIR")) {
        for (i = 0; i < n; i++) gt_ir_dump(funcs[i], stderr);
    }

    obj = gt_codegen_build((const GtFunc *const *)funcs, n, abi, err, errcap);
    free_funcs(funcs, n);
    if (!obj) return -1;

    gt_rt_add_exit(obj, abi);
    gt_rt_add_puts(obj, abi);
    if (!bits32 && gt_front_used_floats()) gt_rt_add_floats(obj, abi);
    add_string_literals(obj);
    if (win) {
        gt_rt_add_start(obj, abi, "main");
        entry = "__gt_start";
    } else {
        entry = "main";
    }
    if (bits32) {
        rc = is_linux ? gt_elf_link32(obj, out_path, entry, err, errcap)
                      : gt_pe_link32(obj, out_path, entry, err, errcap);
    } else {
        rc = is_linux ? gt_elf_link(obj, out_path, entry, err, errcap)
                      : gt_pe_link(obj, out_path, entry, err, errcap);
    }
    gt_obj_free(obj);
    return rc;
}

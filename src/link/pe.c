#include "gt_obj.h"

#include "gt_x64.h"

#define IMAGE_BASE 0x140000000ull
#define SEC_ALIGN 0x1000u
#define FILE_ALIGN 0x200u

typedef struct LSec {
    char name[16];
    uint8_t *data;
    uint32_t size;
    uint32_t capacity;
    uint32_t flags;
    uint32_t rva;
    uint32_t foff;
} LSec;

static uint32_t align_up(uint32_t v, uint32_t a) {
    return a ? ((v + a - 1) / a) * a : v;
}

static uint32_t sec_characteristics(uint32_t flags) {
    if (flags & GT_SEC_TEXT) return 0x60000020;
    if (flags & GT_SEC_DATA) return 0xC0000040;
    return 0x40000040;
}

static void put_u16(GtBuf *b, uint16_t v) { gt_buf_u16(b, v); }
static void put_u32(GtBuf *b, uint32_t v) { gt_buf_u32(b, v); }
static void put_u64(GtBuf *b, uint64_t v) { gt_buf_u64(b, v); }
static void put_name8(GtBuf *b, const char *name) {
    char tmp[8];
    memset(tmp, 0, sizeof(tmp));
    if (name) strncpy(tmp, name, 8);
    gt_buf_add(b, tmp, 8);
}

static int find_section(const GtObject *o, const char *name) {
    uint32_t i;
    for (i = 0; i < o->nsections; i++) {
        if (strcmp(o->sections[i].name, name) == 0) return (int)i;
    }
    return -1;
}

static int resolve_symbol(const GtObject *o, LSec *secs, uint32_t nsyms_unused, const char *name, uint32_t *out) {
    const GtSymbol *s;
    GT_UNUSED(nsyms_unused);
    s = gt_obj_find_symbol(o, name);
    if (!s) return -1;
    if (s->kind == GT_SYM_IMPORT) {
        /* 由调用方通过 iat 表单独处理，这里不应命中 */
        return -1;
    }
    if (s->section >= o->nsections) return -1;
    *out = secs[s->section].rva + s->offset;
    return 0;
}

int gt_pe_link(const GtObject *o, const char *path, const char *entry, char *err, size_t errcap) {
    LSec secs[GT_MAX_SECTIONS + 2];
    uint32_t nsec = 0;
    uint32_t i, r;
    uint32_t nimports = 0;
    uint32_t import_idx[64];
    uint32_t iat_slot[64];
    GtBuf *rdata_extra = gt_buf_new();
    uint32_t name_off[64];
    uint32_t dll_off = 0;
    uint32_t rdata_extra_base = 0;
    uint32_t idata_size;
    uint32_t entry_rva = 0;
    uint32_t headers_size;
    uint32_t size_of_image;
    int text_i, rdata_i, idata_i, rdata_sec = -1;
    GtBuf *out = NULL;
    FILE *f = NULL;
    int rc = -1;
    const char *dll = NULL;

    if (!o || !path || !entry) {
        if (err && errcap) snprintf(err, errcap, "pe: 参数无效\n");
        goto done;
    }
    memset(secs, 0, sizeof(secs));

    /* 1) 复制对象里的段 */
    for (i = 0; i < o->nsections; i++) {
        const GtSection *s = &o->sections[i];
        snprintf(secs[nsec].name, sizeof(secs[nsec].name), "%s", s->name);
        secs[nsec].size = (uint32_t)s->buf->len;
        secs[nsec].capacity = secs[nsec].size;
        secs[nsec].data = (uint8_t *)gt_xcalloc(secs[nsec].size ? secs[nsec].size : 1, 1);
        if (secs[nsec].size) memcpy(secs[nsec].data, s->buf->data, secs[nsec].size);
        secs[nsec].flags = s->flags;
        nsec++;
    }
    text_i = find_section(o, ".text");
    rdata_i = find_section(o, ".rdata");
    rdata_sec = rdata_i;
    if (text_i < 0) {
        if (err && errcap) snprintf(err, errcap, "pe: 缺少 .text 段\n");
        goto done;
    }

    /* 2) 收集导入符号（单一 DLL） */
    for (i = 0; i < o->nsyms; i++) {
        const GtSymbol *s = &o->syms[i];
        if (s->kind != GT_SYM_IMPORT) continue;
        if (nimports >= 64) {
            if (err && errcap) snprintf(err, errcap, "pe: 导入符号过多\n");
            goto done;
        }
        if (strncmp(s->name, "__imp_", 6) != 0) continue;
        if (!dll && s->dll[0]) dll = s->dll;
        if (dll && s->dll[0] && strcmp(dll, s->dll) != 0) {
            if (err && errcap) snprintf(err, errcap, "pe: 暂只支持单一 DLL（%s / %s）", dll, s->dll);
            goto done;
        }
        import_idx[nimports] = i;
        nimports++;
    }

    /* 3) .rdata 追加 hint/name 与 DLL 名 */
    for (i = 0; i < nimports; i++) {
        const GtSymbol *s = &o->syms[import_idx[i]];
        const char *fn = s->name + 6;
        name_off[i] = (uint32_t)rdata_extra->len;
        gt_buf_u16(rdata_extra, 0); /* Hint */
        gt_buf_add(rdata_extra, fn, strlen(fn) + 1);
        if (rdata_extra->len & 1u) gt_buf_u8(rdata_extra, 0);
    }
    if (dll) {
        dll_off = (uint32_t)rdata_extra->len;
        gt_buf_add(rdata_extra, dll, strlen(dll) + 1);
        if (rdata_extra->len & 1u) gt_buf_u8(rdata_extra, 0);
    }

    /* 4) 追加 .rdata / .idata 段头 */
    if (rdata_sec < 0 && rdata_extra->len) {
        snprintf(secs[nsec].name, sizeof(secs[nsec].name), ".rdata");
        secs[nsec].flags = GT_SEC_RDONLY;
        rdata_sec = (int)nsec;
        nsec++;
    }
    idata_size = 40 + (nimports + 1) * 8 + (nimports + 1) * 8;
    idata_i = (int)nsec;
    snprintf(secs[idata_i].name, sizeof(secs[idata_i].name), ".idata");
    secs[idata_i].flags = GT_SEC_DATA;
    secs[idata_i].size = idata_size;
    secs[idata_i].capacity = idata_size;
    secs[idata_i].data = (uint8_t *)gt_xcalloc(idata_size, 1);
    nsec++;

    /* 把 rdata_extra 并入 .rdata */
    if (rdata_sec >= 0 && rdata_extra->len) {
        LSec *rs = &secs[rdata_sec];
        uint32_t old = rs->size;
        rdata_extra_base = old;
        rs->size = old + (uint32_t)rdata_extra->len;
        rs->capacity = rs->size;
        rs->data = (uint8_t *)gt_xrealloc(rs->data, rs->size);
        memcpy(rs->data + old, rdata_extra->data, rdata_extra->len);
    }

    /* 5) 布局 RVA 与文件偏移 */
    {
        uint32_t rva = 0x1000;
        for (i = 0; i < nsec; i++) {
            secs[i].rva = rva;
            rva += align_up(secs[i].size ? secs[i].size : 1, SEC_ALIGN);
        }
        size_of_image = rva;
        headers_size = align_up(0x188u + 40u * nsec, FILE_ALIGN);
        {
            uint32_t foff = headers_size;
            for (i = 0; i < nsec; i++) {
                secs[i].foff = foff;
                foff += align_up(secs[i].size ? secs[i].size : 1, FILE_ALIGN);
            }
        }
    }

    /* 6) 填充导入表（ILT/IAT/descriptor） */
    {
        LSec *id = &secs[idata_i];
        LSec *rd = rdata_sec >= 0 ? &secs[rdata_sec] : NULL;
        uint32_t ilt_rva = id->rva + 40;
        uint32_t iat_rva = ilt_rva + (nimports + 1) * 8;
        if (dll && rd) {
            /* descriptor 0 */
            uint32_t off = 0;
            uint32_t v;
            v = ilt_rva;
            memcpy(id->data + off, &v, 4);
            v = rd->rva + rdata_extra_base + dll_off;
            memcpy(id->data + off + 12, &v, 4);
            v = iat_rva;
            memcpy(id->data + off + 16, &v, 4);
        }
        for (i = 0; i < nimports; i++) {
            uint32_t v = rd->rva + rdata_extra_base + name_off[i];
            iat_slot[i] = iat_rva + i * 8;
            memcpy(id->data + 40 + i * 8, &v, 4);
            memcpy(id->data + 40 + (nimports + 1) * 8 + i * 8, &v, 4);
        }
    }

    /* 7) 补重定位 */
    for (r = 0; r < o->nrelocs; r++) {
        const GtReloc *rel = &o->relocs[r];
        uint32_t target = 0;
        const GtSymbol *s = gt_obj_find_symbol(o, rel->sym);
        if (!s) {
            if (err && errcap) snprintf(err, errcap, "pe: 未定义符号 %s\n", rel->sym);
            goto done;
        }
        if (s->kind == GT_SYM_IMPORT) {
            uint32_t k;
            int found = 0;
            for (k = 0; k < nimports; k++) {
                if (strcmp(o->syms[import_idx[k]].name, s->name) == 0) {
                    target = iat_slot[k];
                    found = 1;
                    break;
                }
            }
            if (!found) {
                if (err && errcap) snprintf(err, errcap, "pe: 导入未登记 %s\n", rel->sym);
                goto done;
            }
        } else {
            if (s->section >= o->nsections || rel->section >= nsec) {
                if (err && errcap) snprintf(err, errcap, "pe: 符号段无效 %s\n", rel->sym);
                goto done;
            }
            target = secs[s->section].rva + s->offset;
        }
        if (rel->section >= nsec || rel->offset + 4 > secs[rel->section].size) {
            if (err && errcap) snprintf(err, errcap, "pe: 重定位位置越界 %s\n", rel->sym);
            goto done;
        }
        if (rel->kind == GT_RELOC_REL32) {
            int32_t disp = (int32_t)((int64_t)target + rel->addend - (int64_t)(secs[rel->section].rva + rel->offset + 4));
            memcpy(secs[rel->section].data + rel->offset, &disp, 4);
        } else {
            uint64_t va = IMAGE_BASE + target + (uint64_t)rel->addend;
            if (rel->offset + 8 > secs[rel->section].size) {
                if (err && errcap) snprintf(err, errcap, "pe: ABS64 越界\n");
                goto done;
            }
            memcpy(secs[rel->section].data + rel->offset, &va, 8);
        }
    }

    /* 8) 入口 */
    if (resolve_symbol(o, secs, nsec, entry, &entry_rva) != 0) {
        if (err && errcap) snprintf(err, errcap, "pe: 找不到入口符号 %s\n", entry);
        goto done;
    }

    /* 9) 写 PE 头 */
    out = gt_buf_new();
    {
        uint8_t dos[0x80];
        uint32_t e_lfanew = 0x80;
        uint32_t size_code = 0, size_init = 0;
        memset(dos, 0, sizeof(dos));
        dos[0] = 'M';
        dos[1] = 'Z';
        memcpy(dos + 0x3C, &e_lfanew, 4);
        gt_buf_add(out, dos, sizeof(dos));

        gt_buf_add(out, "PE\0\0", 4);
        put_u16(out, 0x8664);
        put_u16(out, (uint16_t)nsec);
        put_u32(out, 0);
        put_u32(out, 0);
        put_u32(out, 0);
        put_u16(out, 240);
        put_u16(out, 0x0022); /* EXECUTABLE_IMAGE | LARGE_ADDRESS_AWARE */

        for (i = 0; i < nsec; i++) {
            if (secs[i].flags & GT_SEC_TEXT) size_code += align_up(secs[i].size, FILE_ALIGN);
            else size_init += align_up(secs[i].size, FILE_ALIGN);
        }

        put_u16(out, 0x20B); /* PE32+ */
        gt_buf_u8(out, 1);
        gt_buf_u8(out, 0);
        put_u32(out, size_code);
        put_u32(out, size_init);
        put_u32(out, 0);
        put_u32(out, entry_rva);
        put_u32(out, secs[text_i].rva);
        put_u64(out, IMAGE_BASE);
        put_u32(out, SEC_ALIGN);
        put_u32(out, FILE_ALIGN);
        put_u16(out, 6);
        put_u16(out, 0);
        put_u16(out, 0);
        put_u16(out, 0);
        put_u16(out, 6);
        put_u16(out, 0);
        put_u32(out, 0);
        put_u32(out, size_of_image);
        put_u32(out, headers_size);
        put_u32(out, 0);
        put_u16(out, 3); /* CONSOLE */
        put_u16(out, 0);
        put_u64(out, 0x100000);
        put_u64(out, 0x1000);
        put_u64(out, 0x100000);
        put_u64(out, 0x1000);
        put_u32(out, 0);
        put_u32(out, 16);
        for (i = 0; i < 16; i++) {
            if (i == 1) {
                put_u32(out, secs[idata_i].rva);
                put_u32(out, 40);
            } else if (i == 12) {
                put_u32(out, secs[idata_i].rva + 40 + (nimports + 1) * 8);
                put_u32(out, (nimports + 1) * 8);
            } else {
                put_u32(out, 0);
                put_u32(out, 0);
            }
        }

        for (i = 0; i < nsec; i++) {
            put_name8(out, secs[i].name);
            put_u32(out, secs[i].size);
            put_u32(out, secs[i].rva);
            put_u32(out, align_up(secs[i].size, FILE_ALIGN));
            put_u32(out, secs[i].foff);
            put_u32(out, 0);
            put_u32(out, 0);
            put_u16(out, 0);
            put_u16(out, 0);
            put_u32(out, sec_characteristics(secs[i].flags));
        }
        while (out->len < headers_size) gt_buf_u8(out, 0);
    }

    /* 10) 写段数据 */
    for (i = 0; i < nsec; i++) {
        uint32_t raw = align_up(secs[i].size, FILE_ALIGN);
        gt_buf_add(out, secs[i].data, secs[i].size);
        while (out->len < secs[i].foff + raw) gt_buf_u8(out, 0);
    }

    f = fopen(path, "wb");
    if (!f) {
        if (err && errcap) snprintf(err, errcap, "pe: 无法写入 %s\n", path);
        goto done;
    }
    if (fwrite(out->data, 1, out->len, f) != out->len) {
        if (err && errcap) snprintf(err, errcap, "pe: 写入失败 %s\n", path);
        goto done;
    }
    rc = 0;

done:
    if (f) fclose(f);
    if (out) gt_buf_free(out);
    gt_buf_free(rdata_extra);
    for (i = 0; i < nsec; i++) free(secs[i].data);
    return rc;
}

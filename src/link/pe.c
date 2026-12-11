#include "gt_obj.h"

#include "gt_x64.h"

#define SEC_ALIGN 0x1000u
#define FILE_ALIGN 0x200u

typedef struct LSec {
    char name[16];
    uint8_t *data;
    uint32_t size;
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

static int obj_sec_to_out(int obj_idx, const int *sec_map) {
    if (obj_idx < 0 || obj_idx >= GT_MAX_SECTIONS) return -1;
    return sec_map[obj_idx];
}

/* bits = 32：PE32（i386）；bits = 64：PE32+（x86-64） */
static int pe_link_bits(const GtObject *o, const char *path, const char *entry, int bits, char *err, size_t errcap) {
    LSec secs[GT_MAX_SECTIONS + 4];
    int sec_map[GT_MAX_SECTIONS];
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
    uint32_t opt_size = bits == 32 ? 224u : 240u;
    uint32_t thunk = bits == 32 ? 4u : 8u;
    uint64_t image_base = bits == 32 ? 0x400000ull : 0x140000000ull;
    uint32_t headers_size, size_of_image;
    int text_i, rdata_i, idata_i = -1, rdata_sec = -1;
    GtBuf *out = NULL;
    FILE *f = NULL;
    int rc = -1;
    const char *dll = NULL;

    if (!o || !path || !entry) {
        if (err && errcap) snprintf(err, errcap, "pe: 参数无效\n");
        return -1;
    }
    memset(secs, 0, sizeof(secs));
    for (i = 0; i < GT_MAX_SECTIONS; i++) sec_map[i] = -1;

    /* 1) 复制非空段（空段会产生非法 PE 镜像，直接跳过） */
    for (i = 0; i < o->nsections; i++) {
        const GtSection *s = &o->sections[i];
        if (s->buf->len == 0) continue;
        snprintf(secs[nsec].name, sizeof(secs[nsec].name), "%s", s->name);
        secs[nsec].size = (uint32_t)s->buf->len;
        secs[nsec].data = (uint8_t *)gt_xmalloc(secs[nsec].size);
        memcpy(secs[nsec].data, s->buf->data, secs[nsec].size);
        secs[nsec].flags = s->flags;
        sec_map[i] = (int)nsec;
        nsec++;
    }
    text_i = obj_sec_to_out(find_section(o, ".text"), sec_map);
    rdata_i = find_section(o, ".rdata");
    rdata_sec = obj_sec_to_out(rdata_i, sec_map);
    if (text_i < 0) {
        if (err && errcap) snprintf(err, errcap, "pe: 缺少非空 .text\n");
        goto done;
    }

    /* 2) 收集导入（单一 DLL） */
    for (i = 0; i < o->nsyms; i++) {
        const GtSymbol *s = &o->syms[i];
        if (s->kind != GT_SYM_IMPORT || strncmp(s->name, "__imp_", 6) != 0) continue;
        if (nimports >= 64) {
            if (err && errcap) snprintf(err, errcap, "pe: 导入符号过多\n");
            goto done;
        }
        if (!dll && s->dll[0]) dll = s->dll;
        if (dll && s->dll[0] && strcmp(dll, s->dll) != 0) {
            if (err && errcap) snprintf(err, errcap, "pe: 暂只支持单一 DLL\n");
            goto done;
        }
        import_idx[nimports++] = i;
    }

    /* 3) .rdata 追加 hint/name 与 DLL 名 */
    for (i = 0; i < nimports; i++) {
        const GtSymbol *s = &o->syms[import_idx[i]];
        const char *fn = s->name + 6;
        name_off[i] = (uint32_t)rdata_extra->len;
        gt_buf_u16(rdata_extra, 0);
        gt_buf_add(rdata_extra, fn, strlen(fn) + 1);
        if (rdata_extra->len & 1u) gt_buf_u8(rdata_extra, 0);
    }
    if (dll) {
        dll_off = (uint32_t)rdata_extra->len;
        gt_buf_add(rdata_extra, dll, strlen(dll) + 1);
        if (rdata_extra->len & 1u) gt_buf_u8(rdata_extra, 0);
    }

    /* 4) 需要时创建 .rdata，再创建 .idata */
    if (rdata_sec < 0 && rdata_extra->len) {
        snprintf(secs[nsec].name, sizeof(secs[nsec].name), ".rdata");
        secs[nsec].flags = GT_SEC_RDONLY;
        rdata_sec = (int)nsec++;
    }
    idata_size = 40 + (nimports + 1) * thunk + (nimports + 1) * thunk;
    idata_i = (int)nsec;
    snprintf(secs[nsec].name, sizeof(secs[nsec].name), ".idata");
    secs[nsec].flags = GT_SEC_DATA;
    secs[nsec].size = idata_size;
    secs[nsec].data = (uint8_t *)gt_xcalloc(idata_size, 1);
    nsec++;

    if (rdata_sec >= 0 && rdata_extra->len) {
        LSec *rs = &secs[rdata_sec];
        uint32_t old = rs->size;
        rdata_extra_base = old;
        rs->size = old + (uint32_t)rdata_extra->len;
        rs->data = (uint8_t *)gt_xrealloc(rs->data ? rs->data : NULL, rs->size);
        if (!rs->data) goto done;
        memcpy(rs->data + old, rdata_extra->data, rdata_extra->len);
    }

    /* 5) 布局 */
    {
        uint32_t rva = 0x1000;
        for (i = 0; i < nsec; i++) {
            secs[i].rva = rva;
            rva += align_up(secs[i].size ? secs[i].size : 1, SEC_ALIGN);
        }
        size_of_image = rva;
        headers_size = align_up(0x80u + 4u + 20u + opt_size + 40u * nsec, FILE_ALIGN);
        {
            uint32_t foff = headers_size;
            for (i = 0; i < nsec; i++) {
                secs[i].foff = foff;
                foff += align_up(secs[i].size ? secs[i].size : 1, FILE_ALIGN);
            }
        }
    }

    /* 6) 导入表内容 */
    {
        LSec *id = &secs[idata_i];
        LSec *rd = rdata_sec >= 0 ? &secs[rdata_sec] : NULL;
        uint32_t ilt_rva = id->rva + 40;
        uint32_t iat_rva = ilt_rva + (nimports + 1) * thunk;
        if (dll && rd) {
            uint32_t v = ilt_rva;
            memcpy(id->data, &v, 4);
            v = rd->rva + rdata_extra_base + dll_off;
            memcpy(id->data + 12, &v, 4);
            v = iat_rva;
            memcpy(id->data + 16, &v, 4);
        }
        for (i = 0; i < nimports; i++) {
            uint32_t v = rd->rva + rdata_extra_base + name_off[i];
            iat_slot[i] = iat_rva + i * thunk;
            if (thunk == 4) {
                memcpy(id->data + 40 + i * 4, &v, 4);
                memcpy(id->data + 40 + (nimports + 1) * 4 + i * 4, &v, 4);
            } else {
                uint64_t v64 = v;
                memcpy(id->data + 40 + i * 8, &v64, 8);
                memcpy(id->data + 40 + (nimports + 1) * 8 + i * 8, &v64, 8);
            }
        }
    }

    /* 7) 重定位 */
    for (r = 0; r < o->nrelocs; r++) {
        const GtReloc *rel = &o->relocs[r];
        const GtSymbol *s = gt_obj_find_symbol(o, rel->sym);
        int out_rel = obj_sec_to_out((int)rel->section, sec_map);
        int out_sym;
        uint32_t target, site;

        if (!s) {
            if (err && errcap) snprintf(err, errcap, "pe: 未定义符号 %s\n", rel->sym);
            goto done;
        }
        if (out_rel < 0) continue; /* 段被跳过 */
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
            out_sym = obj_sec_to_out((int)s->section, sec_map);
            if (out_sym < 0) {
                if (err && errcap) snprintf(err, errcap, "pe: 符号所在段被跳过 %s\n", rel->sym);
                goto done;
            }
            target = secs[out_sym].rva + s->offset;
        }
        site = secs[out_rel].rva + rel->offset;
        if (rel->kind == GT_RELOC_REL32) {
            int32_t disp;
            if (rel->offset + 4 > secs[out_rel].size) {
                if (err && errcap) snprintf(err, errcap, "pe: REL32 越界 %s\n", rel->sym);
                goto done;
            }
            disp = (int32_t)((int64_t)target + rel->addend - (int64_t)(site + 4));
            memcpy(secs[out_rel].data + rel->offset, &disp, 4);
        } else if (rel->kind == GT_RELOC_ABS32) {
            uint32_t va = (uint32_t)(image_base + target + (uint64_t)rel->addend);
            if (rel->offset + 4 > secs[out_rel].size) {
                if (err && errcap) snprintf(err, errcap, "pe: ABS32 越界 %s\n", rel->sym);
                goto done;
            }
            memcpy(secs[out_rel].data + rel->offset, &va, 4);
        } else {
            uint64_t va = image_base + target + (uint64_t)rel->addend;
            if (rel->offset + 8 > secs[out_rel].size) {
                if (err && errcap) snprintf(err, errcap, "pe: ABS64 越界 %s\n", rel->sym);
                goto done;
            }
            memcpy(secs[out_rel].data + rel->offset, &va, 8);
        }
    }

    /* 8) 入口 */
    {
        const GtSymbol *s = gt_obj_find_symbol(o, entry);
        int out_sym;
        if (!s || s->kind == GT_SYM_IMPORT) {
            if (err && errcap) snprintf(err, errcap, "pe: 找不到入口 %s\n", entry);
            goto done;
        }
        out_sym = obj_sec_to_out((int)s->section, sec_map);
        if (out_sym < 0) {
            if (err && errcap) snprintf(err, errcap, "pe: 入口段被跳过 %s\n", entry);
            goto done;
        }
        entry_rva = secs[out_sym].rva + s->offset;
    }

    /* 9) PE 头 */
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
        put_u16(out, bits == 32 ? 0x014C : 0x8664);
        put_u16(out, (uint16_t)nsec);
        put_u32(out, 0);
        put_u32(out, 0);
        put_u32(out, 0);
        put_u16(out, (uint16_t)opt_size);
        put_u16(out, bits == 32 ? 0x0102 : 0x0022); /* 32BIT_MACHINE | EXECUTABLE */

        for (i = 0; i < nsec; i++) {
            if (secs[i].flags & GT_SEC_TEXT) size_code += align_up(secs[i].size, FILE_ALIGN);
            else size_init += align_up(secs[i].size, FILE_ALIGN);
        }

        put_u16(out, bits == 32 ? 0x010B : 0x020B);
        gt_buf_u8(out, 1);
        gt_buf_u8(out, 0);
        put_u32(out, size_code);
        put_u32(out, size_init);
        put_u32(out, 0);
        put_u32(out, entry_rva);
        put_u32(out, secs[text_i].rva);
        if (bits == 32) put_u32(out, secs[text_i].rva); /* BaseOfData */
        if (bits == 32) put_u32(out, (uint32_t)image_base);
        else put_u64(out, image_base);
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
        put_u16(out, 3);
        put_u16(out, 0);
        if (bits == 32) {
            put_u32(out, 0x100000);
            put_u32(out, 0x1000);
            put_u32(out, 0x100000);
            put_u32(out, 0x1000);
        } else {
            put_u64(out, 0x100000);
            put_u64(out, 0x1000);
            put_u64(out, 0x100000);
            put_u64(out, 0x1000);
        }
        put_u32(out, 0);
        put_u32(out, 16);
        for (i = 0; i < 16; i++) {
            if (i == 1) {
                put_u32(out, secs[idata_i].rva);
                put_u32(out, 40);
            } else if (i == 12) {
                put_u32(out, secs[idata_i].rva + 40 + (nimports + 1) * thunk);
                put_u32(out, (nimports + 1) * thunk);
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

    /* 10) 段数据 */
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

int gt_pe_link(const GtObject *o, const char *path, const char *entry, char *err, size_t errcap) {
    return pe_link_bits(o, path, entry, 64, err, errcap);
}

int gt_pe_link32(const GtObject *o, const char *path, const char *entry, char *err, size_t errcap) {
    return pe_link_bits(o, path, entry, 32, err, errcap);
}

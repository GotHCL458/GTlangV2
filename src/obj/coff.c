#include "gt_obj.h"

static uint32_t align_up(uint32_t v, uint32_t a) {
    return a ? ((v + a - 1) / a) * a : v;
}

static uint32_t section_characteristics(uint32_t flags) {
    if (flags & GT_SEC_TEXT) return 0x60000020;  /* CODE | EXECUTE | READ */
    if (flags & GT_SEC_DATA) return 0xC0000040;  /* INITIALIZED_DATA | READ | WRITE */
    return 0x40000040;                           /* INITIALIZED_DATA | READ */
}

static void put_u32(GtBuf *b, uint32_t v) { gt_buf_u32(b, v); }
static void put_name8(GtBuf *b, const char *name) {
    char tmp[8];
    memset(tmp, 0, sizeof(tmp));
    if (name) strncpy(tmp, name, 8);
    gt_buf_add(b, tmp, 8);
}

static uint16_t coff_reloc_type(GtRelocKind kind, int bits) {
    if (bits == 32) {
        return (uint16_t)(kind == GT_RELOC_ABS32 ? 0x0006 : 0x0014); /* DIR32 / REL32 */
    }
    return (uint16_t)(kind == GT_RELOC_ABS64 ? 0x0001 : 0x0004);     /* ADDR64 / REL32 */
}

static int write_coff_bits(const GtObject *o, const char *path, int bits, char *err, size_t errcap) {
    GtBuf *out = gt_buf_new();
    GtBuf *strtab = gt_buf_new();
    uint32_t i, r, nsec;
    uint32_t *sym_str_off = NULL;
    uint32_t *raw_off = NULL;
    uint32_t *rel_off = NULL;
    uint32_t *rel_count = NULL;
    uint32_t cur;
    FILE *f = NULL;
    int rc = -1;

    if (!o || !path || o->nsections == 0) {
        if (err && errcap) snprintf(err, errcap, "coff: empty object\n");
        gt_buf_free(out);
        gt_buf_free(strtab);
        return -1;
    }
    nsec = o->nsections;
    raw_off = (uint32_t *)gt_xcalloc(nsec, sizeof(uint32_t));
    rel_off = (uint32_t *)gt_xcalloc(nsec, sizeof(uint32_t));
    rel_count = (uint32_t *)gt_xcalloc(nsec, sizeof(uint32_t));
    sym_str_off = (uint32_t *)gt_xcalloc(o->nsyms ? o->nsyms : 1, sizeof(uint32_t));

    /* 字符串表：先占 4 字节长度 */
    gt_buf_u32(strtab, 0);
    for (i = 0; i < o->nsyms; i++) {
        sym_str_off[i] = (uint32_t)strtab->len;
        gt_buf_add(strtab, o->syms[i].name, strlen(o->syms[i].name) + 1);
    }
    while ((strtab->len & 3u) != 0) gt_buf_u8(strtab, 0);
    {
        uint8_t *p = strtab->data;
        uint32_t size = (uint32_t)strtab->len;
        p[0] = (uint8_t)(size & 0xFF);
        p[1] = (uint8_t)((size >> 8) & 0xFF);
        p[2] = (uint8_t)((size >> 16) & 0xFF);
        p[3] = (uint8_t)((size >> 24) & 0xFF);
    }

    /* 统计每个节的原始数据偏移与重定位 */
    cur = 20 + 40 * nsec;
    for (i = 0; i < nsec; i++) {
        raw_off[i] = align_up(cur, 4);
        cur = raw_off[i] + (uint32_t)o->sections[i].buf->len;
    }
    for (i = 0; i < nsec; i++) {
        for (r = 0; r < o->nrelocs; r++) {
            if (o->relocs[r].section == i) rel_count[i]++;
        }
    }
    for (i = 0; i < nsec; i++) {
        if (rel_count[i]) {
            rel_off[i] = align_up(cur, 4);
            cur = rel_off[i] + rel_count[i] * 10;
        }
    }
    {
        uint32_t symtab_off = align_up(cur, 4);
        uint32_t total = symtab_off + o->nsyms * 18 + (uint32_t)strtab->len;

        /* 文件头 */
        gt_buf_u16(out, bits == 32 ? 0x014Cu : 0x8664u); /* I386 / AMD64 */
        gt_buf_u16(out, (uint16_t)nsec);
        put_u32(out, 0); /* TimeDateStamp */
        put_u32(out, o->nsyms ? symtab_off : 0);
        put_u32(out, o->nsyms);
        gt_buf_u16(out, 0); /* SizeOfOptionalHeader */
        gt_buf_u16(out, 0x0000); /* Characteristics */

        /* 节表 */
        for (i = 0; i < nsec; i++) {
            const GtSection *s = &o->sections[i];
            put_name8(out, s->name);
            put_u32(out, (uint32_t)s->buf->len); /* VirtualSize（obj 中通常为 0，这里填实际大小便于查看） */
            put_u32(out, 0);                     /* VirtualAddress */
            put_u32(out, (uint32_t)s->buf->len); /* SizeOfRawData */
            put_u32(out, raw_off[i]);            /* PointerToRawData */
            put_u32(out, rel_count[i] ? rel_off[i] : 0);
            put_u32(out, 0);
            gt_buf_u16(out, (uint16_t)rel_count[i]);
            gt_buf_u16(out, 0);
            put_u32(out, section_characteristics(s->flags));
        }

        /* 原始数据 */
        for (i = 0; i < nsec; i++) {
            while (out->len < raw_off[i]) gt_buf_u8(out, 0);
            gt_buf_add(out, o->sections[i].buf->data, o->sections[i].buf->len);
        }

        /* 重定位 */
        for (i = 0; i < nsec; i++) {
            if (!rel_count[i]) continue;
            while (out->len < rel_off[i]) gt_buf_u8(out, 0);
            for (r = 0; r < o->nrelocs; r++) {
                uint32_t si;
                uint32_t sym_index = 0xFFFFFFFFu;
                const GtReloc *rel = &o->relocs[r];
                if (rel->section != i) continue;
                if (bits == 32 && rel->kind == GT_RELOC_ABS64) {
                    if (err && errcap) snprintf(err, errcap, "coff32: 不支持 64 位绝对重定位 %s", rel->sym);
                    goto done;
                }
                for (si = 0; si < o->nsyms; si++) {
                    if (strcmp(o->syms[si].name, rel->sym) == 0) {
                        sym_index = si;
                        break;
                    }
                }
                if (sym_index == 0xFFFFFFFFu) {
                    if (err && errcap) snprintf(err, errcap, "coff: 未定义符号 %s", rel->sym);
                    goto done;
                }
                put_u32(out, rel->offset);
                put_u32(out, sym_index);
                gt_buf_u16(out, coff_reloc_type(rel->kind, bits));
            }
        }

        /* 符号表 */
        while (out->len < symtab_off) gt_buf_u8(out, 0);
        for (i = 0; i < o->nsyms; i++) {
            const GtSymbol *s = &o->syms[i];
            put_u32(out, 0); /* Name：全部走字符串表 */
            put_u32(out, sym_str_off[i]);
            put_u32(out, s->offset);
            gt_buf_u16(out, (uint16_t)(s->kind == GT_SYM_IMPORT ? 0 : s->section + 1));
            gt_buf_u16(out, 0); /* Type */
            {
                uint8_t storage = (s->kind == GT_SYM_LOCAL) ? 3 : 2; /* STATIC / EXTERNAL */
                gt_buf_u8(out, storage);
                gt_buf_u8(out, 0); /* NumberOfAuxSymbols */
            }
        }

        /* 字符串表 */
        gt_buf_add(out, strtab->data, strtab->len);

        if (out->len != total) {
            if (err && errcap) snprintf(err, errcap, "coff: 内部大小不一致 (%u != %u)", (unsigned)out->len,
                                        (unsigned)total);
            goto done;
        }
    }

    f = fopen(path, "wb");
    if (!f) {
        if (err && errcap) snprintf(err, errcap, "coff: 无法写入 %s", path);
        goto done;
    }
    if (fwrite(out->data, 1, out->len, f) != out->len) {
        if (err && errcap) snprintf(err, errcap, "coff: 写入失败 %s", path);
        goto done;
    }
    rc = 0;

done:
    if (f) fclose(f);
    free(raw_off);
    free(rel_off);
    free(rel_count);
    free(sym_str_off);
    gt_buf_free(strtab);
    gt_buf_free(out);
    return rc;
}

int gt_obj_write_coff(const GtObject *o, const char *path, char *err, size_t errcap) {
    return write_coff_bits(o, path, 64, err, errcap);
}

int gt_obj_write_coff32(const GtObject *o, const char *path, char *err, size_t errcap) {
    return write_coff_bits(o, path, 32, err, errcap);
}

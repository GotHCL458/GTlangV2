#include "gt_obj.h"

#include <time.h>

/* ELF64 可重定位目标文件（ET_REL）写出 */

static uint32_t align_up(uint32_t v, uint32_t a) {
    return a ? ((v + a - 1) / a) * a : v;
}

static void put_u16(GtBuf *b, uint16_t v) { gt_buf_u16(b, v); }
static void put_u32(GtBuf *b, uint32_t v) { gt_buf_u32(b, v); }
static void put_u64(GtBuf *b, uint64_t v) { gt_buf_u64(b, v); }

static uint32_t section_type_flags(uint32_t flags) {
    if (flags & GT_SEC_TEXT) return 6;  /* ALLOC|EXEC */
    if (flags & GT_SEC_DATA) return 3;  /* WRITE|ALLOC */
    return 2;                            /* ALLOC */
}

static uint32_t sym_shndx(const GtObject *o, const GtSymbol *s) {
    if (s->kind == GT_SYM_IMPORT) return 0;
    if (s->section >= o->nsections) return 0;
    return s->section + 1;
}

typedef struct ElfSecOut {
    const char *name;
    uint32_t type;
    uint64_t flags;
    uint64_t align;
    GtBuf *data;
    uint32_t link;
    uint32_t info;
    uint64_t entsize;
    uint32_t name_off;
    uint32_t offset;
} ElfSecOut;

static void add_name(GtBuf *strtab, uint32_t *off, const char *name) {
    *off = (uint32_t)strtab->len;
    gt_buf_add(strtab, name, strlen(name) + 1);
}

int gt_obj_write_elf(const GtObject *o, const char *path, char *err, size_t errcap) {
    GtBuf *file = gt_buf_new();
    GtBuf *strtab = gt_buf_new();
    GtBuf *symtab = gt_buf_new();
    GtBuf *rela[GT_MAX_SECTIONS];
    ElfSecOut *secs = NULL;
    uint32_t sec_count = 0, sec_cap = 0;
    uint32_t i, r, nglobals = 0;
    uint32_t *sym_names = NULL;
    uint32_t shstr_off = 0;
    uint32_t symtab_idx = 0, strtab_idx = 0;
    uint32_t sec_name_off[GT_MAX_SECTIONS];
    uint64_t shoff;
    FILE *f = NULL;
    int rc = -1;

    if (!o || !path || o->nsections == 0) {
        if (err && errcap) snprintf(err, errcap, "elf: 空对象\n");
        gt_buf_free(file);
        gt_buf_free(strtab);
        gt_buf_free(symtab);
        return -1;
    }
    memset(rela, 0, sizeof(rela));
    memset(sec_name_off, 0, sizeof(sec_name_off));

    /* 字符串表：节名 + 符号名 */
    add_name(strtab, &shstr_off, "");
    for (i = 0; i < o->nsections; i++) add_name(strtab, &sec_name_off[i], o->sections[i].name);
    sym_names = (uint32_t *)gt_xcalloc(o->nsyms ? o->nsyms : 1, sizeof(uint32_t));
    for (i = 0; i < o->nsyms; i++) add_name(strtab, &sym_names[i], o->syms[i].name);

    /* 符号表：0 号空符号 + 局部 + 全局/导入 */
    gt_buf_reserve(symtab, 24);
    memset(symtab->data, 0, 24);
    symtab->len = 24;
    for (i = 0; i < o->nsyms; i++) {
        const GtSymbol *s = &o->syms[i];
        if (s->kind != GT_SYM_LOCAL) continue;
        put_u32(symtab, sym_names[i]);
        gt_buf_u8(symtab, (uint8_t)(0x00 | 0x01)); /* LOCAL | OBJECT */
        gt_buf_u8(symtab, 0);
        put_u16(symtab, (uint16_t)sym_shndx(o, s));
        put_u64(symtab, s->offset);
        put_u64(symtab, 0);
    }
    for (i = 0; i < o->nsyms; i++) {
        const GtSymbol *s = &o->syms[i];
        if (s->kind == GT_SYM_LOCAL) continue;
        put_u32(symtab, sym_names[i]);
        gt_buf_u8(symtab, (uint8_t)(0x10 | (s->kind == GT_SYM_IMPORT ? 0x00 : 0x02))); /* GLOBAL | (NOTYPE|FUNC) */
        gt_buf_u8(symtab, 0);
        put_u16(symtab, (uint16_t)sym_shndx(o, s));
        put_u64(symtab, s->kind == GT_SYM_IMPORT ? 0 : s->offset);
        put_u64(symtab, 0);
        nglobals++;
    }

    /* 每个有重定位的段生成 .rela.<name> */
    for (i = 0; i < o->nsections; i++) {
        uint32_t count = 0;
        for (r = 0; r < o->nrelocs; r++) {
            if (o->relocs[r].section == i) count++;
        }
        if (!count) continue;
        rela[i] = gt_buf_new();
        for (r = 0; r < o->nrelocs; r++) {
            const GtReloc *rel = &o->relocs[r];
            uint32_t k, sym_index = 0xFFFFFFFFu;
            if (rel->section != i) continue;
            for (k = 0; k < o->nsyms; k++) {
                if (strcmp(o->syms[k].name, rel->sym) == 0) {
                    uint32_t local_count = 0, ord = 0, j2;
                    for (j2 = 0; j2 < o->nsyms; j2++) {
                        if (o->syms[j2].kind == GT_SYM_LOCAL) local_count++;
                    }
                    for (j2 = 0; j2 < k; j2++) {
                        if (o->syms[j2].kind != GT_SYM_LOCAL) ord++;
                    }
                    if (o->syms[k].kind == GT_SYM_LOCAL) {
                        uint32_t l = 0;
                        for (j2 = 0; j2 < k; j2++) {
                            if (o->syms[j2].kind == GT_SYM_LOCAL) l++;
                        }
                        sym_index = l + 1;
                    } else {
                        sym_index = local_count + 1 + ord;
                    }
                    break;
                }
            }
            if (sym_index == 0xFFFFFFFFu) {
                if (err && errcap) snprintf(err, errcap, "elf: 未定义符号 %s\n", rel->sym);
                goto done;
            }
            put_u64(rela[i], rel->offset);
            put_u64(rela[i], ((uint64_t)sym_index << 32) | (rel->kind == GT_RELOC_ABS64 ? 1u : 2u));
            put_u64(rela[i], (uint64_t)(int64_t)rel->addend);
        }
    }

    /* 组织输出节：NULL + 对象段 + rela + symtab + strtab */
    sec_cap = 1 + o->nsections + o->nsections + 2;
    secs = (ElfSecOut *)gt_xcalloc(sec_cap, sizeof(ElfSecOut));
    memset(&secs[sec_count++], 0, sizeof(ElfSecOut)); /* NULL */
    for (i = 0; i < o->nsections; i++) {
        ElfSecOut *s = &secs[sec_count++];
        s->name = o->sections[i].name;
        s->type = 1; /* PROGBITS */
        s->flags = section_type_flags(o->sections[i].flags);
        s->align = o->sections[i].align ? o->sections[i].align : 1;
        s->data = gt_buf_new();
        gt_buf_add(s->data, o->sections[i].buf->data, o->sections[i].buf->len);
        s->name_off = sec_name_off[i];
    }
    for (i = 0; i < o->nsections; i++) {
        if (!rela[i]) continue;
        {
            ElfSecOut *s = &secs[sec_count++];
            char nm[32];
            snprintf(nm, sizeof(nm), ".rela%s", o->sections[i].name);
            s->name = gt_xstrdup(nm);
            add_name(strtab, &s->name_off, s->name);
            s->type = 4; /* RELA */
            s->flags = 0x40; /* INFO_LINK */
            s->align = 8;
            s->data = rela[i];
            s->entsize = 24;
            s->info = i + 1;
            rela[i] = NULL; /* 所有权转移 */
        }
    }
    {
        ElfSecOut *s = &secs[sec_count++];
        add_name(strtab, &s->name_off, ".symtab");
        s->name = ".symtab";
        s->type = 2;
        s->align = 8;
        s->data = symtab;
        s->entsize = 24;
        symtab_idx = sec_count - 1;
        s->info = 1 + (uint32_t)((symtab->len / 24) - 1 - nglobals); /* 第一个全局符号索引 */
    }
    {
        ElfSecOut *s = &secs[sec_count++];
        add_name(strtab, &s->name_off, ".strtab");
        s->name = ".strtab";
        s->type = 3;
        s->align = 1;
        s->data = strtab;
        strtab_idx = sec_count - 1;
    }
    for (i = 0; i < sec_count; i++) {
        if (secs[i].type == 2) secs[i].link = strtab_idx;
        if (secs[i].type == 4) secs[i].link = symtab_idx;
    }

    /* 计算布局：先数据，后节头表 */
    {
        uint32_t off = 64 + sec_count * 64;
        for (i = 1; i < sec_count; i++) {
            off = align_up(off, (uint32_t)secs[i].align);
            secs[i].offset = off;
            off += (uint32_t)secs[i].data->len;
        }
        shoff = align_up(off, 8);
    }

    /* ELF 头 */
    gt_buf_u8(file, 0x7F);
    gt_buf_u8(file, 'E');
    gt_buf_u8(file, 'L');
    gt_buf_u8(file, 'F');
    gt_buf_u8(file, 2); /* ELFCLASS64 */
    gt_buf_u8(file, 1); /* ELFDATA2LSB */
    gt_buf_u8(file, 1); /* EV_CURRENT */
    gt_buf_u8(file, 0);
    gt_buf_reserve(file, 8);
    memset(file->data + file->len, 0, 8);
    file->len += 8;
    put_u16(file, 1);    /* ET_REL */
    put_u16(file, 0x3E); /* EM_X86_64 */
    put_u32(file, 1);
    put_u64(file, 0);
    put_u64(file, shoff);
    put_u32(file, 0);
    put_u16(file, 64);
    put_u16(file, 64);
    put_u16(file, (uint16_t)sec_count);
    put_u16(file, (uint16_t)strtab_idx);

    /* 节数据 */
    for (i = 1; i < sec_count; i++) {
        while (file->len < secs[i].offset) gt_buf_u8(file, 0);
        gt_buf_add(file, secs[i].data->data, secs[i].data->len);
    }
    while (file->len < shoff) gt_buf_u8(file, 0);

    /* 节头表 */
    for (i = 0; i < sec_count; i++) {
        put_u32(file, secs[i].name_off);
        put_u32(file, secs[i].type);
        put_u64(file, secs[i].flags);
        put_u64(file, 0);
        put_u64(file, i == 0 ? 0 : secs[i].offset);
        put_u64(file, secs[i].data ? secs[i].data->len : 0);
        put_u32(file, secs[i].link);
        put_u32(file, secs[i].info);
        put_u64(file, secs[i].align);
        put_u64(file, secs[i].entsize);
    }

    f = fopen(path, "wb");
    if (!f) {
        if (err && errcap) snprintf(err, errcap, "elf: 无法写入 %s\n", path);
        goto done;
    }
    if (fwrite(file->data, 1, file->len, f) != file->len) {
        if (err && errcap) snprintf(err, errcap, "elf: 写入失败 %s\n", path);
        goto done;
    }
    rc = 0;

done:
    if (f) fclose(f);
    for (i = 0; i < sec_count; i++) {
        if (secs[i].name && secs[i].type == 4 && secs[i].name[0] == '.' &&
            strncmp(secs[i].name, ".rela", 5) == 0)
            free((void *)secs[i].name);
    }
    free(secs);
    free(sym_names);
    for (i = 0; i < o->nsections; i++) {
        if (rela[i]) gt_buf_free(rela[i]);
    }
    gt_buf_free(symtab);
    gt_buf_free(strtab);
    gt_buf_free(file);
    return rc;
}

/* ---------------- ELF32（i386，ET_REL，RELA） ---------------- */

typedef struct Elf32SecOut {
    const char *name;
    uint32_t type;
    uint32_t flags;
    uint32_t align;
    GtBuf *data;
    uint32_t link;
    uint32_t info;
    uint32_t entsize;
    uint32_t name_off;
    uint32_t offset;
} Elf32SecOut;

static uint32_t elf32_flags(uint32_t f) {
    if (f & GT_SEC_TEXT) return 2 | 4; /* ALLOC | EXEC */
    if (f & GT_SEC_DATA) return 1 | 2; /* WRITE | ALLOC */
    return 2;                          /* ALLOC */
}

int gt_obj_write_elf32(const GtObject *o, const char *path, char *err, size_t errcap) {
    GtBuf *file = gt_buf_new();
    GtBuf *strtab = gt_buf_new();
    GtBuf *symtab = gt_buf_new();
    GtBuf *rela[GT_MAX_SECTIONS];
    Elf32SecOut *secs = NULL;
    uint32_t sec_count = 0, sec_cap = 0;
    uint32_t i, r, nlocals = 0;
    uint32_t *sym_names = NULL;
    uint32_t shstr_off = 0;
    uint32_t symtab_idx = 0, strtab_idx = 0;
    uint32_t sec_name_off[GT_MAX_SECTIONS];
    uint32_t shoff;
    FILE *f = NULL;
    int rc = -1;

    if (!o || !path || o->nsections == 0) {
        if (err && errcap) snprintf(err, errcap, "elf32: 空对象\n");
        gt_buf_free(file);
        gt_buf_free(strtab);
        gt_buf_free(symtab);
        return -1;
    }
    memset(rela, 0, sizeof(rela));
    memset(sec_name_off, 0, sizeof(sec_name_off));

    add_name(strtab, &shstr_off, "");
    for (i = 0; i < o->nsections; i++) add_name(strtab, &sec_name_off[i], o->sections[i].name);
    sym_names = (uint32_t *)gt_xcalloc(o->nsyms ? o->nsyms : 1, sizeof(uint32_t));
    for (i = 0; i < o->nsyms; i++) add_name(strtab, &sym_names[i], o->syms[i].name);

    /* 符号表：0 号空符号 + 局部 + 全局/导入（16 字节/项） */
    gt_buf_reserve(symtab, 16);
    memset(symtab->data, 0, 16);
    symtab->len = 16;
    for (i = 0; i < o->nsyms; i++) {
        const GtSymbol *s = &o->syms[i];
        uint32_t shndx;
        if (s->kind != GT_SYM_LOCAL) continue;
        shndx = (s->kind == GT_SYM_IMPORT || s->section >= o->nsections) ? 0 : s->section + 1;
        put_u32(symtab, sym_names[i]);
        put_u32(symtab, s->offset);
        put_u32(symtab, 0);
        gt_buf_u8(symtab, 0x01); /* LOCAL | OBJECT */
        gt_buf_u8(symtab, 0);
        put_u16(symtab, (uint16_t)shndx);
        nlocals++;
    }
    for (i = 0; i < o->nsyms; i++) {
        const GtSymbol *s = &o->syms[i];
        uint32_t shndx;
        if (s->kind == GT_SYM_LOCAL) continue;
        shndx = (s->kind == GT_SYM_IMPORT || s->section >= o->nsections) ? 0 : s->section + 1;
        put_u32(symtab, sym_names[i]);
        put_u32(symtab, s->kind == GT_SYM_IMPORT ? 0 : s->offset);
        put_u32(symtab, 0);
        gt_buf_u8(symtab, (uint8_t)(0x10 | (s->kind == GT_SYM_IMPORT ? 0x00 : 0x02)));
        gt_buf_u8(symtab, 0);
        put_u16(symtab, (uint16_t)shndx);
    }

    /* 每个有重定位的段生成 .rela.<name>（12 字节/项） */
    for (i = 0; i < o->nsections; i++) {
        uint32_t count = 0;
        for (r = 0; r < o->nrelocs; r++) {
            if (o->relocs[r].section == i) count++;
        }
        if (!count) continue;
        rela[i] = gt_buf_new();
        for (r = 0; r < o->nrelocs; r++) {
            const GtReloc *rel = &o->relocs[r];
            uint32_t k, sym_index = 0xFFFFFFFFu, l = 0, ord = 0, rtype;
            if (rel->section != i) continue;
            if (rel->kind == GT_RELOC_ABS64) {
                if (err && errcap) snprintf(err, errcap, "elf32: 不支持 64 位绝对重定位 %s\n", rel->sym);
                goto done;
            }
            for (k = 0; k < o->nsyms; k++) {
                if (strcmp(o->syms[k].name, rel->sym) == 0) {
                    uint32_t j2;
                    for (j2 = 0; j2 < k; j2++) {
                        if (o->syms[j2].kind == GT_SYM_LOCAL) l++;
                    }
                    for (j2 = 0; j2 < k; j2++) {
                        if (o->syms[j2].kind != GT_SYM_LOCAL) ord++;
                    }
                    sym_index = (o->syms[k].kind == GT_SYM_LOCAL) ? (l + 1) : (nlocals + 1 + ord);
                    break;
                }
            }
            if (sym_index == 0xFFFFFFFFu) {
                if (err && errcap) snprintf(err, errcap, "elf32: 未定义符号 %s\n", rel->sym);
                goto done;
            }
            rtype = (rel->kind == GT_RELOC_ABS32) ? 1u : 2u; /* R_386_32 / R_386_PC32 */
            put_u32(rela[i], rel->offset);
            put_u32(rela[i], ((sym_index << 8) | rtype));
            put_u32(rela[i], (uint32_t)rel->addend);
        }
    }

    sec_cap = 1 + o->nsections + o->nsections + 2;
    secs = (Elf32SecOut *)gt_xcalloc(sec_cap, sizeof(Elf32SecOut));
    memset(&secs[sec_count++], 0, sizeof(Elf32SecOut)); /* NULL */
    for (i = 0; i < o->nsections; i++) {
        Elf32SecOut *s = &secs[sec_count++];
        s->name = o->sections[i].name;
        s->type = 1;
        s->flags = elf32_flags(o->sections[i].flags);
        s->align = o->sections[i].align ? o->sections[i].align : 1;
        s->data = gt_buf_new();
        gt_buf_add(s->data, o->sections[i].buf->data, o->sections[i].buf->len);
        s->name_off = sec_name_off[i];
    }
    for (i = 0; i < o->nsections; i++) {
        if (!rela[i]) continue;
        {
            Elf32SecOut *s = &secs[sec_count++];
            char nm[32];
            snprintf(nm, sizeof(nm), ".rela%s", o->sections[i].name);
            s->name = gt_xstrdup(nm);
            add_name(strtab, &s->name_off, s->name);
            s->type = 4;      /* RELA */
            s->flags = 0x40;  /* INFO_LINK */
            s->align = 4;
            s->data = rela[i];
            s->entsize = 12;
            s->info = i + 1;
            rela[i] = NULL;
        }
    }
    {
        Elf32SecOut *s = &secs[sec_count++];
        add_name(strtab, &s->name_off, ".symtab");
        s->name = ".symtab";
        s->type = 2;
        s->align = 4;
        s->data = symtab;
        s->entsize = 16;
        symtab_idx = sec_count - 1;
        s->info = 1 + nlocals;
    }
    {
        Elf32SecOut *s = &secs[sec_count++];
        add_name(strtab, &s->name_off, ".strtab");
        s->name = ".strtab";
        s->type = 3;
        s->align = 1;
        s->data = strtab;
        strtab_idx = sec_count - 1;
    }
    for (i = 0; i < sec_count; i++) {
        if (secs[i].type == 2) secs[i].link = strtab_idx;
        if (secs[i].type == 4) secs[i].link = symtab_idx;
    }

    {
        uint32_t off = 52 + sec_count * 40;
        for (i = 1; i < sec_count; i++) {
            off = align_up(off, secs[i].align);
            secs[i].offset = off;
            off += (uint32_t)secs[i].data->len;
        }
        shoff = align_up(off, 4);
    }

    /* ELF32 头（52 字节） */
    gt_buf_u8(file, 0x7F);
    gt_buf_u8(file, 'E');
    gt_buf_u8(file, 'L');
    gt_buf_u8(file, 'F');
    gt_buf_u8(file, 1); /* ELFCLASS32 */
    gt_buf_u8(file, 1);
    gt_buf_u8(file, 1);
    gt_buf_u8(file, 0);
    gt_buf_reserve(file, 8);
    memset(file->data + file->len, 0, 8);
    file->len += 8;
    put_u16(file, 1);   /* ET_REL */
    put_u16(file, 3);   /* EM_386 */
    put_u32(file, 1);
    put_u32(file, 0);   /* e_entry */
    put_u32(file, 0);   /* e_phoff */
    put_u32(file, shoff);
    put_u32(file, 0);   /* e_flags */
    put_u16(file, 52);  /* e_ehsize */
    put_u16(file, 0);   /* e_phentsize（ET_REL 无程序头） */
    put_u16(file, 0);   /* e_phnum */
    put_u16(file, 40);  /* e_shentsize */
    put_u16(file, (uint16_t)sec_count);
    put_u16(file, (uint16_t)strtab_idx);

    for (i = 1; i < sec_count; i++) {
        while (file->len < secs[i].offset) gt_buf_u8(file, 0);
        gt_buf_add(file, secs[i].data->data, secs[i].data->len);
    }
    while (file->len < shoff) gt_buf_u8(file, 0);

    for (i = 0; i < sec_count; i++) {
        put_u32(file, secs[i].name_off);
        put_u32(file, secs[i].type);
        put_u32(file, secs[i].flags);
        put_u32(file, 0); /* addr */
        put_u32(file, i == 0 ? 0 : secs[i].offset);
        put_u32(file, secs[i].data ? (uint32_t)secs[i].data->len : 0);
        put_u32(file, secs[i].link);
        put_u32(file, secs[i].info);
        put_u32(file, secs[i].align);
        put_u32(file, secs[i].entsize);
    }

    f = fopen(path, "wb");
    if (!f) {
        if (err && errcap) snprintf(err, errcap, "elf32: 无法写入 %s\n", path);
        goto done;
    }
    if (fwrite(file->data, 1, file->len, f) != file->len) {
        if (err && errcap) snprintf(err, errcap, "elf32: 写入失败 %s\n", path);
        goto done;
    }
    rc = 0;

done:
    if (f) fclose(f);
    for (i = 0; i < sec_count; i++) {
        if (secs && secs[i].name && secs[i].type == 4 && strncmp(secs[i].name, ".rela", 5) == 0)
            free((void *)secs[i].name);
    }
    free(secs);
    free(sym_names);
    for (i = 0; i < o->nsections; i++) {
        if (rela[i]) gt_buf_free(rela[i]);
    }
    gt_buf_free(symtab);
    gt_buf_free(strtab);
    gt_buf_free(file);
    return rc;
}

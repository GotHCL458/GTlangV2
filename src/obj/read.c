#include "gt_obj.h"

/* 统一对象模型读取器：COFF(32/64) 与 ELF(32/64, ET_REL)。用于把内嵌 TCC
 * 编译出的 C 目标文件并入自研后端产出的对象，再交给自带链接器。 */

static uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static uint32_t rd32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static uint64_t rd64(const uint8_t *p) { return (uint64_t)rd32(p) | ((uint64_t)rd32(p + 4) << 32); }

static uint32_t sec_flags_from_coff(uint32_t chars) {
    uint32_t f = 0;
    if (chars & 0x20) f |= GT_SEC_TEXT;
    if (chars & 0x80000000u) f |= GT_SEC_DATA;
    if (!(chars & 0x20) && !(chars & 0x80000000u)) f |= GT_SEC_RDONLY;
    return f;
}

static uint8_t *read_all(const char *path, long *out_len) {
    FILE *f = fopen(path, "rb");
    uint8_t *buf;
    long n;
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    n = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (n <= 0) {
        fclose(f);
        return NULL;
    }
    buf = (uint8_t *)gt_xmalloc((size_t)n);
    if (fread(buf, 1, (size_t)n, f) != (size_t)n) {
        free(buf);
        fclose(f);
        return NULL;
    }
    fclose(f);
    *out_len = n;
    return buf;
}

/* ---------------- COFF ---------------- */

static GtObject *read_coff(const uint8_t *buf, long len, uint16_t machine, char *err, size_t errcap) {
    GtObject *o = gt_obj_new();
    uint16_t nsec = rd16(buf + 2);
    uint32_t symptr = rd32(buf + 8);
    uint32_t nsyms = rd32(buf + 12);
    uint16_t optsz = rd16(buf + 16);
    uint32_t strtab = symptr + nsyms * 18;
    char **sym_names = NULL;
    int32_t sec_map[GT_MAX_SECTIONS + 8];
    uint32_t i;

    if (nsec > GT_MAX_SECTIONS) {
        if (err && errcap) snprintf(err, errcap, "coff: 段过多 %u\n", nsec);
        gt_obj_free(o);
        return NULL;
    }
    if (strtab + 4 > (uint32_t)len) {
        if (err && errcap) snprintf(err, errcap, "coff: 字符串表越界\n");
        gt_obj_free(o);
        return NULL;
    }
    for (i = 0; i < nsec; i++) sec_map[i] = -1;

    for (i = 0; i < nsec; i++) {
        const uint8_t *sh = buf + 20 + optsz + i * 40;
        char name[16];
        uint32_t rawsz = rd32(sh + 16);
        uint32_t rawptr = rd32(sh + 20);
        uint32_t chars = rd32(sh + 36);
        uint32_t sec;
        memset(name, 0, sizeof(name));
        memcpy(name, sh, 8);
        if (name[0] == '/') {
            uint32_t off = (uint32_t)atoi(name + 1);
            if (strtab + off < (uint32_t)len) snprintf(name, sizeof(name), "%s", (const char *)buf + strtab + off);
        }
        /* 跳过链接器/调试元数据段（其重定位类型不在支持范围）与空段 */
        if (strncmp(name, ".debug", 6) == 0 || strncmp(name, ".drectve", 8) == 0 ||
            strncmp(name, ".pdata", 6) == 0 || strncmp(name, ".xdata", 6) == 0 ||
            strncmp(name, ".llvm", 5) == 0 || rawsz == 0) {
            continue;
        }
        sec = gt_obj_add_section(o, name, sec_flags_from_coff(chars), 16);
        if (sec == (uint32_t)-1) break;
        sec_map[i] = (int32_t)sec;
        if (rawsz && rawptr + rawsz <= (uint32_t)len) {
            uint32_t off = gt_obj_reserve(o, sec, rawsz);
            gt_obj_write_bytes(o, sec, off, buf + rawptr, rawsz);
        }
    }

    if (nsyms) {
        sym_names = (char **)gt_xcalloc(nsyms, sizeof(char *));
        for (i = 0; i < nsyms; i++) {
            const uint8_t *sym = buf + symptr + i * 18;
            uint32_t name_off = rd32(sym);
            char tmp[160];
            if (name_off == 0) {
                uint32_t off = rd32(sym + 4);
                if (strtab + off < (uint32_t)len) snprintf(tmp, sizeof(tmp), "%s", (const char *)buf + strtab + off);
                else snprintf(tmp, sizeof(tmp), "sym%u", i);
            } else {
                memset(tmp, 0, sizeof(tmp));
                memcpy(tmp, sym, 8);
            }
            sym_names[i] = gt_xstrdup(tmp);
        }

        for (i = 0; i < nsyms; i++) {
            const uint8_t *sym = buf + symptr + i * 18;
            uint32_t value = rd32(sym + 8);
            int16_t secnum = (int16_t)rd16(sym + 12);
            uint8_t storage = sym[16];
            uint8_t naux = sym[17];
            GtSymKind kind = (storage == 2) ? GT_SYM_GLOBAL : GT_SYM_LOCAL;
            /* 无段的静态符号（调试/文件符号）与匿名符号不进入链接模型 */
            if (sym_names[i][0] == '\0' || (storage == 3 && secnum == 0)) {
                i += naux;
                continue;
            }
            if (secnum == -1) {
                gt_obj_add_symbol(o, sym_names[i], GT_SYM_GLOBAL, 0xFFFFFFFFu, value, NULL);
            } else if (secnum > 0 && secnum <= (int16_t)nsec && sec_map[secnum - 1] >= 0) {
                gt_obj_add_symbol(o, sym_names[i], kind, (uint32_t)sec_map[secnum - 1], value, NULL);
            }
            i += naux; /* 跳过辅助符号 */
        }

        /* 重定位：按节表逐个处理（跳过被过滤的段） */
        for (i = 0; i < nsec; i++) {
            const uint8_t *sh = buf + 20 + optsz + i * 40;
            uint32_t relptr = rd32(sh + 24);
            uint16_t nrel = rd16(sh + 32);
            uint16_t r;
            if (sec_map[i] < 0 || relptr == 0) continue;
            for (r = 0; r < nrel; r++) {
                const uint8_t *rel = buf + relptr + (uint32_t)r * 10;
                uint32_t off = rd32(rel);
                uint32_t symidx = rd32(rel + 4);
                uint16_t type = rd16(rel + 8);
                GtRelocKind kind;
                if (symidx >= nsyms) continue;
                if (machine == 0x014C) {
                    if (type == 0x0006) kind = GT_RELOC_ABS32;
                    else if (type == 0x0014) kind = GT_RELOC_REL32;
                    else if (type == 0x0001) continue; /* I386_ABSOLUTE：空操作 */
                    else {
                        if (err && errcap) snprintf(err, errcap, "coff32: 不支持的重定位类型 0x%x\n", type);
                        for (r = 0; r < nsyms; r++) free(sym_names[r]);
                        free(sym_names);
                        gt_obj_free(o);
                        return NULL;
                    }
                } else if (type == 0x0001) {
                    kind = GT_RELOC_ABS64;
                } else if (type >= 0x0004 && type <= 0x0009) {
                    kind = GT_RELOC_REL32;
                } else {
                    if (err && errcap) snprintf(err, errcap, "coff: 不支持的重定位类型 0x%x\n", type);
                    for (r = 0; r < nsyms; r++) free(sym_names[r]);
                    free(sym_names);
                    gt_obj_free(o);
                    return NULL;
                }
                gt_obj_add_reloc(o, (uint32_t)sec_map[i], off, kind, sym_names[symidx], 0);
            }
        }
        for (i = 0; i < nsyms; i++) free(sym_names[i]);
        free(sym_names);
    }
    return o;
}

/* ---------------- ELF（32/64 位，ET_REL） ---------------- */

static GtObject *read_elf(const uint8_t *buf, long len, char *err, size_t errcap) {
    GtObject *o = gt_obj_new();
    bool is64 = buf[4] == 2;
    uint64_t shoff = is64 ? rd64(buf + 0x28) : rd32(buf + 0x20);
    uint16_t shentsize = is64 ? rd16(buf + 0x3A) : rd16(buf + 0x2E);
    uint16_t shnum = is64 ? rd16(buf + 0x3C) : rd16(buf + 0x30);
    uint16_t shstrndx = is64 ? rd16(buf + 0x3E) : rd16(buf + 0x32);
    const uint8_t *shstr;
    uint32_t *sec_map = NULL;
    uint32_t i;

    if (shentsize == 0 || shoff + (uint64_t)shnum * shentsize > (uint64_t)len || shnum == 0) {
        if (err && errcap) snprintf(err, errcap, "elf: 节表越界\n");
        gt_obj_free(o);
        return NULL;
    }
    shstr = buf + (is64 ? rd64(buf + shoff + (uint64_t)shstrndx * shentsize + 0x18)
                        : rd32(buf + shoff + (uint64_t)shstrndx * shentsize + 0x10));
    sec_map = (uint32_t *)gt_xcalloc(shnum, sizeof(uint32_t));
    for (i = 0; i < shnum; i++) sec_map[i] = 0xFFFFFFFFu;

    for (i = 1; i < shnum; i++) {
        const uint8_t *sh = buf + shoff + (uint64_t)i * shentsize;
        uint32_t name_off = rd32(sh);
        uint32_t type = rd32(sh + 4);
        uint64_t flags = is64 ? rd64(sh + 8) : rd32(sh + 8);
        uint64_t off = is64 ? rd64(sh + 0x18) : rd32(sh + 0x10);
        uint64_t size = is64 ? rd64(sh + 0x20) : rd32(sh + 0x14);
        const char *name = (const char *)shstr + name_off;
        uint32_t sflags = 0;
        if (type != 1 && type != 8) continue; /* PROGBITS / NOBITS */
        /* 跳过不需要的元数据段（无展开/调试支持，避免其专用重定位类型） */
        if (strncmp(name, ".eh_frame", 9) == 0 || strncmp(name, ".note", 5) == 0 ||
            strncmp(name, ".comment", 8) == 0 || strncmp(name, ".llvm", 5) == 0 ||
            strncmp(name, ".debug", 6) == 0 || strncmp(name, ".gcc_except", 11) == 0) {
            continue;
        }
        if (flags & 0x4) sflags |= GT_SEC_TEXT;
        else if (flags & 0x1) sflags |= GT_SEC_DATA;
        else sflags |= GT_SEC_RDONLY;
        sec_map[i] = gt_obj_add_section(o, name, sflags, 16);
        if (type == 1 && size && off + size <= (uint64_t)len) {
            uint32_t o2 = gt_obj_reserve(o, sec_map[i], (uint32_t)size);
            gt_obj_write_bytes(o, sec_map[i], o2, buf + off, (uint32_t)size);
        } else if (type == 8 && size) {
            gt_obj_reserve(o, sec_map[i], (uint32_t)size);
        }
    }

    /* 符号表 */
    {
        int symtab = -1, strtab = -1;
        char **names = NULL;
        uint32_t nsyms = 0;
        for (i = 1; i < shnum; i++) {
            const uint8_t *sh = buf + shoff + (uint64_t)i * shentsize;
            uint32_t type = rd32(sh + 4);
            if (type == 2) {
                symtab = (int)i;
                strtab = (int)(is64 ? rd32(sh + 0x28) : rd32(sh + 0x18));
            }
        }
        if (symtab >= 0 && strtab >= 0) {
            const uint8_t *sh = buf + shoff + (uint64_t)symtab * shentsize;
            uint64_t off = is64 ? rd64(sh + 0x18) : rd32(sh + 0x10);
            uint64_t size = is64 ? rd64(sh + 0x20) : rd32(sh + 0x14);
            uint32_t entsize = (uint32_t)(is64 ? 24u : 16u);
            const uint8_t *ssh = buf + shoff + (uint64_t)strtab * shentsize;
            const uint8_t *sstr = buf + (is64 ? rd64(ssh + 0x18) : rd32(ssh + 0x10));
            uint32_t n = (uint32_t)(size / entsize);
            nsyms = n;
            names = (char **)gt_xcalloc(n ? n : 1, sizeof(char *));
            for (i = 0; i < n; i++) {
                const uint8_t *sym = buf + off + (uint64_t)i * entsize;
                uint32_t name_off = rd32(sym);
                uint8_t info = is64 ? sym[4] : sym[12];
                uint16_t shndx = is64 ? rd16(sym + 6) : rd16(sym + 14);
                uint64_t value = is64 ? rd64(sym + 8) : rd32(sym + 4);
                GtSymKind kind = ((info >> 4) == 0) ? GT_SYM_LOCAL : GT_SYM_GLOBAL;
                const char *nm = (const char *)sstr + name_off;
                char tmp[160];
                if (!nm[0]) {
                    /* 匿名符号（如节符号）：合成稳定名称，供重定位引用 */
                    snprintf(tmp, sizeof(tmp), "sym%u", i);
                } else {
                    snprintf(tmp, sizeof(tmp), "%s", nm);
                }
                names[i] = gt_xstrdup(tmp);
                if (i == 0) continue;
                if (shndx == 0) {
                    gt_obj_add_symbol(o, names[i], GT_SYM_GLOBAL, 0xFFFFFFFFu, (uint32_t)value, NULL);
                } else if (shndx < shnum && sec_map[shndx] != 0xFFFFFFFFu) {
                    gt_obj_add_symbol(o, names[i], kind, sec_map[shndx], (uint32_t)value, NULL);
                }
            }
        }
        /* 重定位（.rela.* / .rel.*） */
        for (i = 1; i < shnum; i++) {
            const uint8_t *sh = buf + shoff + (uint64_t)i * shentsize;
            uint32_t type = rd32(sh + 4);
            uint64_t off, size;
            uint32_t target = is64 ? rd32(sh + 0x2C) : rd32(sh + 0x1C);
            uint32_t n, k, entsize;
            if (type != 4 && type != 9) continue; /* SHT_RELA / SHT_REL */
            if (target >= shnum || sec_map[target] == 0xFFFFFFFFu) continue;
            off = is64 ? rd64(sh + 0x18) : rd32(sh + 0x10);
            size = is64 ? rd64(sh + 0x20) : rd32(sh + 0x14);
            if (is64) entsize = (type == 4) ? 24u : 16u;
            else entsize = (type == 4) ? 12u : 8u;
            n = (uint32_t)(size / entsize);
            for (k = 0; k < n; k++) {
                const uint8_t *rel = buf + off + (uint64_t)k * entsize;
                uint64_t r_off;
                uint64_t r_info;
                int64_t addend;
                uint32_t symidx, rtype;
                const char *nm;
                GtRelocKind kind;
                if (is64) {
                    r_off = rd64(rel);
                    r_info = rd64(rel + 8);
                    addend = (type == 4) ? (int64_t)rd64(rel + 16) : 0;
                    symidx = (uint32_t)(r_info >> 32);
                    rtype = (uint32_t)(r_info & 0xFFFFFFFFu);
                } else {
                    r_off = rd32(rel);
                    r_info = rd32(rel + 4);
                    addend = (type == 4) ? (int32_t)rd32(rel + 8) : 0;
                    symidx = (uint32_t)(r_info >> 8);
                    rtype = (uint32_t)(r_info & 0xFFu);
                }
                if (symidx >= nsyms) continue;
                nm = names[symidx];
                if (is64) {
                    if (rtype == 8) {
                        /* TCC 的 R_X86_64_RELATIVE（.uw_base）：PE 运行时元数据，静态链接时忽略 */
                        continue;
                    }
                    if (rtype == 1) kind = GT_RELOC_ABS64;
                    else if (rtype == 2 || rtype == 4) kind = GT_RELOC_REL32;
                    else if (rtype == 10 || rtype == 11) kind = GT_RELOC_ABS32; /* R_X86_64_32 / 32S */
                    else {
                        if (err && errcap) snprintf(err, errcap, "elf: 不支持的重定位类型 %u（%s）\n", rtype, nm);
                        for (k = 0; k < nsyms; k++) free(names[k]);
                        free(names);
                        free(sec_map);
                        gt_obj_free(o);
                        return NULL;
                    }
                } else {
                    if (rtype == 0) continue; /* R_386_NONE */
                    if (rtype == 1) kind = GT_RELOC_ABS32;
                    else if (rtype == 2) kind = GT_RELOC_REL32;
                    else {
                        if (err && errcap) snprintf(err, errcap, "elf32: 不支持的重定位类型 %u（%s）\n", rtype, nm);
                        for (k = 0; k < nsyms; k++) free(names[k]);
                        free(names);
                        free(sec_map);
                        gt_obj_free(o);
                        return NULL;
                    }
                }
                if (kind == GT_RELOC_REL32 && type == 4) addend += 4; /* RELA 的 -4 已含在 PC32 公式里 */
                /* ELF32 的 SHT_REL 没有显式 addend：它内联在被重定位位置（如 `mov esp, symbol` 的
                 * 段内偏移），必须读回来，否则绝对地址会退化成段首地址。 */
                if (!is64 && kind == GT_RELOC_ABS32 && type == 9) {
                    uint32_t si = sec_map[target];
                    if (si < o->nsections && r_off + 4 <= o->sections[si].buf->len) {
                        addend += (int32_t)rd32(o->sections[si].buf->data + r_off);
                    }
                }
                gt_obj_add_reloc(o, sec_map[target], (uint32_t)r_off, kind, nm, (int32_t)addend);
            }
        }
        if (names) {
            for (i = 0; i < nsyms; i++) free(names[i]);
            free(names);
        }
    }

    free(sec_map);
    return o;
}

GtObject *gt_obj_read(const char *path, char *err, size_t errcap) {
    long len = 0;
    uint8_t *buf;
    GtObject *o = NULL;
    if (!path) return NULL;
    buf = read_all(path, &len);
    if (!buf) {
        if (err && errcap) snprintf(err, errcap, "obj: 无法读取 %s\n", path);
        return NULL;
    }
    if (len > 64 && buf[0] == 0x7F && buf[1] == 'E' && buf[2] == 'L' && buf[3] == 'F') {
        if (buf[4] != 1 && buf[4] != 2) {
            if (err && errcap) snprintf(err, errcap, "obj: 不支持的 ELF 类别 %u\n", buf[4]);
        } else {
            o = read_elf(buf, len, err, errcap);
        }
    } else if (len > 20 && (rd16(buf) == 0x8664 || rd16(buf) == 0x014C)) {
        o = read_coff(buf, len, rd16(buf), err, errcap);
    } else if (len > 2 && buf[0] == 'M' && buf[1] == 'Z') {
        if (err && errcap) snprintf(err, errcap, "obj: 这是可执行文件，请用 gtc inspect 查看 %s\n", path);
    } else {
        if (err && errcap) snprintf(err, errcap, "obj: 未知目标文件格式 %s\n", path);
    }
    free(buf);
    return o;
}

int gt_obj_merge(GtObject *dst, const GtObject *src, char *err, size_t errcap) {
    uint32_t map[GT_MAX_SECTIONS];
    uint32_t base[GT_MAX_SECTIONS];
    uint32_t i;

    if (!dst || !src) return -1;
    for (i = 0; i < src->nsections; i++) {
        uint32_t d;
        int found = -1;
        for (d = 0; d < dst->nsections; d++) {
            if (strcmp(dst->sections[d].name, src->sections[i].name) == 0) {
                found = (int)d;
                break;
            }
        }
        if (found < 0) {
            found = (int)gt_obj_add_section(dst, src->sections[i].name, src->sections[i].flags, src->sections[i].align);
            if (found < 0) {
                if (err && errcap) snprintf(err, errcap, "merge: 段数量超限\n");
                return -1;
            }
        }
        base[i] = (uint32_t)dst->sections[found].buf->len;
        if (src->sections[i].buf->len) {
            uint32_t off = gt_obj_reserve(dst, (uint32_t)found, (uint32_t)src->sections[i].buf->len);
            gt_obj_write_bytes(dst, (uint32_t)found, off, src->sections[i].buf->data, (uint32_t)src->sections[i].buf->len);
        }
        map[i] = (uint32_t)found;
    }
    for (i = 0; i < src->nsyms; i++) {
        const GtSymbol *s = &src->syms[i];
        if (s->kind == GT_SYM_IMPORT) {
            if (!gt_obj_find_symbol(dst, s->name)) {
                gt_obj_add_symbol(dst, s->name, GT_SYM_IMPORT, 0, 0, s->dll);
            }
        } else if (s->section >= src->nsections) {
            gt_obj_add_symbol(dst, s->name, GT_SYM_GLOBAL, 0xFFFFFFFFu, s->offset, s->dll);
        } else {
            /* 若 dst 里已有同名未定义符号，直接改为定义，避免链接时取到未定义项 */
            uint32_t k;
            int replaced = 0;
            for (k = 0; k < dst->nsyms; k++) {
                GtSymbol *d = &dst->syms[k];
                if (strcmp(d->name, s->name) == 0 && d->section >= dst->nsections) {
                    d->kind = s->kind;
                    d->section = map[s->section];
                    d->offset = s->offset + base[s->section];
                    if (s->dll[0]) snprintf(d->dll, sizeof(d->dll), "%s", s->dll);
                    replaced = 1;
                    break;
                }
            }
            if (!replaced) {
                gt_obj_add_symbol(dst, s->name, s->kind, map[s->section], s->offset + base[s->section],
                                  s->dll);
            }
        }
    }
    for (i = 0; i < src->nrelocs; i++) {
        const GtReloc *r = &src->relocs[i];
        if (r->section >= src->nsections) continue;
        gt_obj_add_reloc(dst, map[r->section], r->offset + base[r->section], r->kind, r->sym, r->addend);
    }
    return 0;
}

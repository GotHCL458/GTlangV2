#include "gt_obj.h"

/* gtc inspect：自研查看器
 * - COFF(32/64)、ELF(32/64) 目标文件：统一对象模型（段/符号/重定位/导入）
 * - PE32/PE32+、ELF 可执行文件：头信息/段表/导入表（不依赖外部 objdump/readelf） */

static uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static uint32_t rd32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static uint64_t rd64(const uint8_t *p) { return (uint64_t)rd32(p) | ((uint64_t)rd32(p + 4) << 32); }

static uint8_t *load_file(const char *path, long *out_len) {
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

static const char *reloc_kind_name(GtRelocKind k) {
    switch (k) {
    case GT_RELOC_REL32: return "REL32";
    case GT_RELOC_ABS64: return "ABS64";
    case GT_RELOC_ABS32: return "ABS32";
    default: return "?";
    }
}

static void print_object(const GtObject *o, FILE *out) {
    uint32_t i, r;
    fprintf(out, "对象模型:\n");
    fprintf(out, "  段 (%u)\n", (unsigned)o->nsections);
    for (i = 0; i < o->nsections; i++) {
        const GtSection *s = &o->sections[i];
        char fl[32] = "";
        if (s->flags & GT_SEC_TEXT) strcat(fl, "TEXT ");
        if (s->flags & GT_SEC_DATA) strcat(fl, "DATA ");
        if (s->flags & GT_SEC_RDONLY) strcat(fl, "RO ");
        fprintf(out, "    [%u] %-10s size=%-6u align=%-3u %s\n", (unsigned)i, s->name,
                (unsigned)s->buf->len, (unsigned)s->align, fl);
    }
    fprintf(out, "  符号 (%u)\n", (unsigned)o->nsyms);
    for (i = 0; i < o->nsyms; i++) {
        const GtSymbol *s = &o->syms[i];
        const char *kind = s->kind == GT_SYM_LOCAL ? "LOCAL" : (s->kind == GT_SYM_IMPORT ? "IMPORT" : "GLOBAL");
        if (s->kind == GT_SYM_IMPORT) {
            fprintf(out, "    %-7s %-28s %s\n", kind, s->name, s->dll);
        } else if (s->section < o->nsections) {
            fprintf(out, "    %-7s %-28s %s+0x%x\n", kind, s->name, o->sections[s->section].name,
                    (unsigned)s->offset);
        } else {
            fprintf(out, "    %-7s %-28s (undefined) 0x%x\n", kind, s->name, (unsigned)s->offset);
        }
    }
    fprintf(out, "  重定位 (%u)\n", (unsigned)o->nrelocs);
    for (r = 0; r < o->nrelocs; r++) {
        const GtReloc *rel = &o->relocs[r];
        const char *sec = rel->section < o->nsections ? o->sections[rel->section].name : "?";
        fprintf(out, "    %s+0x%-6x %-6s %-28s addend=%d\n", sec, (unsigned)rel->offset,
                reloc_kind_name(rel->kind), rel->sym, (int)rel->addend);
    }
}

/* ---------------- PE ---------------- */

static uint32_t pe_rva_to_off(const uint8_t *buf, long len, uint32_t rva, uint32_t nsec, uint32_t optsz,
                              const uint8_t *pe_hdr) {
    const uint8_t *sh = pe_hdr + 20 + optsz; /* pe_hdr 指向 COFF 文件头 */
    uint32_t i;
    for (i = 0; i < nsec; i++) {
        const uint8_t *s = sh + i * 40;
        uint32_t vsize = rd32(s + 8);
        uint32_t va = rd32(s + 12);
        uint32_t rawsz = rd32(s + 16);
        uint32_t rawptr = rd32(s + 20);
        uint32_t span = vsize > rawsz ? vsize : rawsz;
        if (rva >= va && rva < va + span) {
            uint32_t off = rawptr + (rva - va);
            return off < (uint32_t)len ? off : 0;
        }
    }
    return 0;
}

static int inspect_pe(const uint8_t *buf, long len, FILE *out, char *err, size_t errcap) {
    uint32_t e_lfanew, nsec, optsz, i;
    const uint8_t *coff, *opt;
    bool plus;
    uint32_t entry, size_image;
    uint64_t image_base;
    uint32_t ndir, dir_off;
    uint32_t imp_rva, imp_size;

    if (len < 0x40) {
        if (err && errcap) snprintf(err, errcap, "inspect: 文件太小\n");
        return -1;
    }
    e_lfanew = rd32(buf + 0x3C);
    if (e_lfanew + 24 > (uint32_t)len || memcmp(buf + e_lfanew, "PE\0\0", 4) != 0) {
        if (err && errcap) snprintf(err, errcap, "inspect: 不是有效的 PE 文件\n");
        return -1;
    }
    coff = buf + e_lfanew + 4;
    nsec = rd16(coff + 2);
    optsz = rd16(coff + 16);
    opt = coff + 20;
    plus = rd16(opt) == 0x20B;
    entry = rd32(opt + 16);
    image_base = plus ? rd64(opt + 24) : rd32(opt + 28);
    size_image = rd32(opt + 56);
    ndir = rd32(opt + (plus ? 108 : 92));
    dir_off = plus ? 112 : 96;
    if (ndir > 16) ndir = 16;

    fprintf(out, "PE %s\n", plus ? "PE32+ (x86-64)" : "PE32 (i386)");
    fprintf(out, "  machine        : 0x%04x\n", (unsigned)rd16(coff));
    fprintf(out, "  image base     : 0x%llx\n", (unsigned long long)image_base);
    fprintf(out, "  entry point    : 0x%x\n", (unsigned)entry);
    fprintf(out, "  image size     : 0x%x\n", (unsigned)size_image);
    fprintf(out, "  subsystem      : %u\n", (unsigned)rd16(opt + (plus ? 68 : 68)));
    fprintf(out, "  段 (%u)\n", (unsigned)nsec);
    for (i = 0; i < nsec && (e_lfanew + 24 + optsz + (i + 1) * 40) <= (uint32_t)len; i++) {
        const uint8_t *s = coff + 20 + optsz + i * 40;
        char name[9];
        memcpy(name, s, 8);
        name[8] = '\0';
        fprintf(out, "    %-8s vsize=0x%-6x vaddr=0x%-8x raw=0x%-6x off=0x%-6x\n", name, (unsigned)rd32(s + 8),
                (unsigned)rd32(s + 12), (unsigned)rd32(s + 16), (unsigned)rd32(s + 20));
    }

    imp_rva = 0;
    imp_size = 0;
    if (ndir > 1 && dir_off + 16 <= optsz) {
        imp_rva = rd32(opt + dir_off + 8);
        imp_size = rd32(opt + dir_off + 12);
    }
    if (imp_rva) {
        uint32_t desc_off = pe_rva_to_off(buf, len, imp_rva, nsec, optsz, coff);
        uint32_t k = 0;
        fprintf(out, "  导入 (%u 描述符)\n", (unsigned)(imp_size ? imp_size / 20 : 0));
        while (desc_off && desc_off + 20 <= (uint32_t)len && k < 32) {
            const uint8_t *desc = buf + desc_off + k * 20;
            uint32_t oft = rd32(desc);
            uint32_t name_rva = rd32(desc + 12);
            uint32_t dll_off;
            uint32_t thunk_off, t = 0;
            if (!oft && !rd32(desc + 16)) break;
            dll_off = pe_rva_to_off(buf, len, name_rva, nsec, optsz, coff);
            fprintf(out, "    %s\n", dll_off ? (const char *)(buf + dll_off) : "<bad name>");
            thunk_off = pe_rva_to_off(buf, len, oft, nsec, optsz, coff);
            while (thunk_off && t < 128) {
                uint64_t ent = plus ? rd64(buf + thunk_off + t * 8) : rd32(buf + thunk_off + t * 4);
                uint32_t hint_off;
                if (!ent) break;
                if (plus ? (ent >> 63) : ((ent >> 31) & 1)) {
                    fprintf(out, "      #%llu (ordinal)\n", (unsigned long long)(ent & 0xFFFF));
                } else {
                    hint_off = pe_rva_to_off(buf, len, (uint32_t)ent, nsec, optsz, coff);
                    fprintf(out, "      %s\n", hint_off ? (const char *)(buf + hint_off + 2) : "<bad thunk>");
                }
                t++;
            }
            k++;
        }
    }
    return 0;
}

/* ---------------- ELF ---------------- */

static int inspect_elf(const uint8_t *buf, long len, const char *path, FILE *out, char *err, size_t errcap) {
    bool is64 = buf[4] == 2;
    uint16_t type = is64 ? rd16(buf + 16) : rd16(buf + 16);
    uint16_t machine = is64 ? rd16(buf + 18) : rd16(buf + 18);
    uint64_t entry = is64 ? rd64(buf + 24) : rd32(buf + 24);
    uint32_t i;

    (void)path;
    if (type == 1) { /* ET_REL：走统一对象模型 */
        GtObject *o = gt_obj_read(path, err, errcap);
        if (!o) return -1;
        fprintf(out, "ELF%s 可重定位目标（ET_REL, machine=%u）\n", is64 ? "64" : "32", (unsigned)machine);
        print_object(o, out);
        gt_obj_free(o);
        return 0;
    }

    fprintf(out, "ELF%s 可执行（%s, machine=%u）\n", is64 ? "64" : "32", type == 2 ? "ET_EXEC" : "ET_DYN",
            (unsigned)machine);
    fprintf(out, "  entry          : 0x%llx\n", (unsigned long long)entry);
    {
        uint64_t phoff = is64 ? rd64(buf + 32) : rd32(buf + 28);
        uint16_t phentsize = is64 ? rd16(buf + 54) : rd16(buf + 42);
        uint16_t phnum = is64 ? rd16(buf + 56) : rd16(buf + 44);
        fprintf(out, "  程序头 (%u)\n", (unsigned)phnum);
        for (i = 0; i < phnum; i++) {
            const uint8_t *ph = buf + phoff + (uint64_t)i * phentsize;
            uint32_t ptype;
            uint64_t off, vaddr, filesz, memsz;
            uint32_t flags;
            if (phoff + (uint64_t)(i + 1) * phentsize > (uint64_t)len) break;
            ptype = rd32(ph);
            if (is64) {
                flags = rd32(ph + 4);
                off = rd64(ph + 8);
                vaddr = rd64(ph + 16);
                filesz = rd64(ph + 32);
                memsz = rd64(ph + 40);
            } else {
                off = rd32(ph + 4);
                vaddr = rd32(ph + 8);
                filesz = rd32(ph + 16);
                memsz = rd32(ph + 20);
                flags = rd32(ph + 24);
            }
            fprintf(out, "    [%u] type=0x%-8x flags=%u off=0x%-6llx vaddr=0x%-10llx filesz=0x%-6llx memsz=0x%llx\n",
                    (unsigned)i, (unsigned)ptype, (unsigned)flags, (unsigned long long)off,
                    (unsigned long long)vaddr, (unsigned long long)filesz, (unsigned long long)memsz);
        }
    }
    return 0;
}

int gt_inspect_file(const char *path, FILE *out, char *err, size_t errcap) {
    uint8_t *buf;
    long len = 0;
    int rc;

    if (!path) {
        if (err && errcap) snprintf(err, errcap, "inspect: 缺少文件\n");
        return -1;
    }
    buf = load_file(path, &len);
    if (!buf) {
        if (err && errcap) snprintf(err, errcap, "inspect: 无法读取 %s\n", path);
        return -1;
    }
    fprintf(out, "文件: %s (%ld 字节)\n", path, len);
    if (len > 0x40 && buf[0] == 'M' && buf[1] == 'Z') {
        rc = inspect_pe(buf, len, out, err, errcap);
    } else if (len > 0x40 && buf[0] == 0x7F && buf[1] == 'E' && buf[2] == 'L' && buf[3] == 'F') {
        rc = inspect_elf(buf, len, path, out, err, errcap);
    } else if (len > 20 && (rd16(buf) == 0x8664 || rd16(buf) == 0x014C)) {
        GtObject *o = gt_obj_read(path, err, errcap);
        if (!o) {
            free(buf);
            return -1;
        }
        fprintf(out, "COFF%s 目标文件\n", rd16(buf) == 0x014C ? "32" : "64");
        print_object(o, out);
        gt_obj_free(o);
        rc = 0;
    } else {
        if (err && errcap) snprintf(err, errcap, "inspect: 无法识别的文件格式 %s\n", path);
        rc = -1;
    }
    free(buf);
    return rc;
}

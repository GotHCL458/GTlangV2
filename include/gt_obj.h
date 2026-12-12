#ifndef GT_OBJ_H
#define GT_OBJ_H

#include "gt_common.h"

#define GT_MAX_SECTIONS 8

typedef enum GtSecFlags {
    GT_SEC_TEXT = 1u << 0,   /* 可执行 */
    GT_SEC_DATA = 1u << 1,   /* 可写 */
    GT_SEC_RDONLY = 1u << 2  /* 只读数据 */
} GtSecFlags;

typedef enum GtSymKind { GT_SYM_LOCAL = 0, GT_SYM_GLOBAL = 1, GT_SYM_IMPORT = 2 } GtSymKind;

typedef enum GtRelocKind {
    GT_RELOC_REL32 = 0,
    GT_RELOC_ABS64 = 1,
    GT_RELOC_ABS32 = 2
} GtRelocKind;

typedef struct GtSection {
    char name[16];
    uint32_t flags;
    uint32_t align;
    GtBuf *buf;
} GtSection;

typedef struct GtSymbol {
    char name[128];
    GtSymKind kind;
    uint32_t section;
    uint32_t offset;
    char dll[64]; /* 仅 IMPORT：如 "kernel32.dll" */
} GtSymbol;

typedef struct GtReloc {
    uint32_t section;
    uint32_t offset;
    GtRelocKind kind;
    char sym[128];
    int32_t addend;
} GtReloc;

typedef struct GtObject {
    GtSection sections[GT_MAX_SECTIONS];
    uint32_t nsections;
    GtSymbol *syms;
    uint32_t nsyms;
    uint32_t syms_cap;
    GtReloc *relocs;
    uint32_t nrelocs;
    uint32_t relocs_cap;
} GtObject;

GtObject *gt_obj_new(void);
void gt_obj_free(GtObject *o);

uint32_t gt_obj_add_section(GtObject *o, const char *name, uint32_t flags, uint32_t align);
uint32_t gt_obj_reserve(GtObject *o, uint32_t sec, uint32_t size);
void gt_obj_write_bytes(GtObject *o, uint32_t sec, uint32_t off, const void *data, uint32_t size);
uint32_t gt_obj_add_symbol(GtObject *o, const char *name, GtSymKind kind, uint32_t sec, uint32_t off, const char *dll);
uint32_t gt_obj_add_reloc(GtObject *o, uint32_t sec, uint32_t off, GtRelocKind kind, const char *sym, int32_t addend);
const GtSymbol *gt_obj_find_symbol(const GtObject *o, const char *name);

int gt_obj_write_coff(const GtObject *o, const char *path, char *err, size_t errcap);
int gt_obj_write_coff32(const GtObject *o, const char *path, char *err, size_t errcap);
int gt_obj_write_elf(const GtObject *o, const char *path, char *err, size_t errcap);
int gt_obj_write_elf32(const GtObject *o, const char *path, char *err, size_t errcap);

/* 读取 COFF/ELF64 目标文件到统一对象模型（按魔数自动识别） */
GtObject *gt_obj_read(const char *path, char *err, size_t errcap);
/* 把 src 合并进 dst（同名段追加，符号/重定位自动修正） */
int gt_obj_merge(GtObject *dst, const GtObject *src, char *err, size_t errcap);

int gt_pe_link(const GtObject *o, const char *path, const char *entry, char *err, size_t errcap);
int gt_pe_link32(const GtObject *o, const char *path, const char *entry, char *err, size_t errcap);
int gt_elf_link(const GtObject *o, const char *path, const char *entry, char *err, size_t errcap);
int gt_elf_link32(const GtObject *o, const char *path, const char *entry, char *err, size_t errcap);

/* 自定义镜像基址的静态 ELF 链接（裸机目标：image_base 通常取 0x100000） */
int gt_elf_link_at(const GtObject *o, const char *path, const char *entry, uint32_t image_base, char *err,
                   size_t errcap);
int gt_elf_link32_at(const GtObject *o, const char *path, const char *entry, uint32_t image_base, char *err,
                     size_t errcap);

/* 自制查看器：COFF/ELF 目标文件以及 PE/ELF 可执行文件 */
int gt_inspect_file(const char *path, FILE *out, char *err, size_t errcap);

#endif /* GT_OBJ_H */

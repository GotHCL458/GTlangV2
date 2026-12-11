#include "gt_obj.h"

#include "gt_x64.h"

#if !defined(_WIN32)
#include <sys/stat.h>
#endif

/* 静态 ELF64 链接器：自有 _start + syscall 直连，不依赖 libc / 系统 ld */

#define ELF_BASE 0x400000u
#define PAGE 0x1000u

static uint32_t align_up(uint32_t v, uint32_t a) {
    return a ? ((v + a - 1) / a) * a : v;
}

static void put_u16(GtBuf *b, uint16_t v) { gt_buf_u16(b, v); }
static void put_u32(GtBuf *b, uint32_t v) { gt_buf_u32(b, v); }
static void put_u64(GtBuf *b, uint64_t v) { gt_buf_u64(b, v); }

static int find_sec(const GtObject *o, uint32_t flag) {
    uint32_t i;
    for (i = 0; i < o->nsections; i++) {
        if (o->sections[i].flags & flag) return (int)i;
    }
    return -1;
}

int gt_elf_link(const GtObject *o, const char *path, const char *entry, char *err, size_t errcap) {
    GtBuf *text = gt_buf_new();
    GtBuf *data = gt_buf_new();
    GtBuf *rodata = gt_buf_new();
    GtBuf *file = NULL;
    int text_i, data_i, rdata_i;
    uint32_t text_file_off, text_vaddr, data_vaddr, rodata_vaddr;
    uint32_t rx_filesz, rw_file_off, rw_size, entry_addr;
    uint32_t start_off, call_disp_off;
    uint32_t base_of[GT_MAX_SECTIONS];
    uint32_t r;
    uint32_t nphdr;
    FILE *f = NULL;
    int rc = -1;

    if (!o || !path || !entry) {
        if (err && errcap) snprintf(err, errcap, "elf-link: 参数无效\n");
        gt_buf_free(text);
        gt_buf_free(data);
        gt_buf_free(rodata);
        return -1;
    }
    memset(base_of, 0, sizeof(base_of));
    text_i = find_sec(o, GT_SEC_TEXT);
    data_i = find_sec(o, GT_SEC_DATA);
    rdata_i = find_sec(o, GT_SEC_RDONLY);
    if (text_i < 0) {
        if (err && errcap) snprintf(err, errcap, "elf-link: 缺少 .text\n");
        gt_buf_free(text);
        gt_buf_free(data);
        gt_buf_free(rodata);
        return -1;
    }
    gt_buf_add(text, o->sections[text_i].buf->data, o->sections[text_i].buf->len);
    if (data_i >= 0) gt_buf_add(data, o->sections[data_i].buf->data, o->sections[data_i].buf->len);
    if (rdata_i >= 0) gt_buf_add(rodata, o->sections[rdata_i].buf->data, o->sections[rdata_i].buf->len);

    /* _start：call main; mov edi,eax; mov eax,60; syscall; ud2 */
    start_off = (uint32_t)text->len;
    gt_x64_call_rel32(text, 0);
    call_disp_off = (uint32_t)text->len - 4;
    gt_x64_mov_rr(text, GT_X64_MODE_32, GT_RAX, GT_RDI);
    gt_x64_mov_ri(text, GT_X64_MODE_32, GT_RAX, 60);
    gt_x64_syscall(text);
    gt_buf_u8(text, 0x0F);
    gt_buf_u8(text, 0x0B);

    rw_size = 0;
    if (data->len || rodata->len) {
        rw_size = align_up((uint32_t)data->len, 16) + (uint32_t)rodata->len;
    }
    nphdr = 2 + (rw_size ? 1 : 0); /* 1~2 个 PT_LOAD + PT_GNU_STACK */
    text_file_off = align_up(64 + 56 * nphdr, 16);
    text_vaddr = ELF_BASE + text_file_off;
    rx_filesz = text_file_off + (uint32_t)text->len;
    data_vaddr = align_up(ELF_BASE + rx_filesz, PAGE);
    rodata_vaddr = data_vaddr + align_up((uint32_t)data->len, 16);
    rw_file_off = align_up(rx_filesz, PAGE);

    base_of[text_i] = text_vaddr;
    if (data_i >= 0) base_of[data_i] = data_vaddr;
    if (rdata_i >= 0) base_of[rdata_i] = rodata_vaddr;

    /* 符号地址解析 */
    {
        uint32_t k;
        for (r = 0; r < o->nrelocs; r++) {
            const GtReloc *rel = &o->relocs[r];
            const GtSymbol *s = gt_obj_find_symbol(o, rel->sym);
            uint32_t site, target;
            GtBuf *buf;
            uint32_t local_off;
            if (!s) {
                if (err && errcap) snprintf(err, errcap, "elf-link: 未定义符号 %s\n", rel->sym);
                goto done;
            }
            if (s->kind == GT_SYM_IMPORT) {
                if (err && errcap) snprintf(err, errcap, "elf-link: 静态 ELF 不支持导入符号 %s\n", rel->sym);
                goto done;
            }
            if (s->section >= o->nsections) {
                if (err && errcap) snprintf(err, errcap, "elf-link: 符号段无效 %s\n", rel->sym);
                goto done;
            }
            target = base_of[s->section] + s->offset;
            if (rel->section == (uint32_t)text_i) buf = text;
            else if (rel->section == (uint32_t)data_i) buf = data;
            else if (rel->section == (uint32_t)rdata_i) buf = rodata;
            else {
                if (err && errcap) snprintf(err, errcap, "elf-link: 重定位段非法 %s\n", rel->sym);
                goto done;
            }
            (void)k;
            local_off = rel->offset;
            site = base_of[rel->section] + local_off;
            if (rel->offset + 4 > buf->len) {
                if (err && errcap) snprintf(err, errcap, "elf-link: 重定位越界 %s\n", rel->sym);
                goto done;
            }
            if (rel->kind == GT_RELOC_REL32) {
                int32_t disp = (int32_t)((int64_t)target + rel->addend - (int64_t)(site + 4));
                memcpy(buf->data + local_off, &disp, 4);
            } else {
                uint64_t va = (uint64_t)target + (uint64_t)rel->addend;
                if (rel->offset + 8 > buf->len) {
                    if (err && errcap) snprintf(err, errcap, "elf-link: ABS64 越界 %s\n", rel->sym);
                    goto done;
                }
                memcpy(buf->data + local_off, &va, 8);
            }
        }
    }

    /* 入口：_start 的 call 指向目标函数 */
    {
        const GtSymbol *s = gt_obj_find_symbol(o, entry);
        int32_t disp;
        if (!s || s->kind == GT_SYM_IMPORT || s->section >= o->nsections) {
            if (err && errcap) snprintf(err, errcap, "elf-link: 找不到入口 %s\n", entry);
            goto done;
        }
        entry_addr = text_vaddr + start_off;
        disp = (int32_t)((int64_t)base_of[s->section] + s->offset - (int64_t)(text_vaddr + call_disp_off + 4));
        memcpy(text->data + call_disp_off, &disp, 4);
    }

    file = gt_buf_new();
    /* ELF 头 */
    gt_buf_u8(file, 0x7F);
    gt_buf_u8(file, 'E');
    gt_buf_u8(file, 'L');
    gt_buf_u8(file, 'F');
    gt_buf_u8(file, 2);
    gt_buf_u8(file, 1);
    gt_buf_u8(file, 1);
    gt_buf_u8(file, 0);
    gt_buf_reserve(file, 8);
    memset(file->data + file->len, 0, 8);
    file->len += 8;
    put_u16(file, 2);         /* ET_EXEC */
    put_u16(file, 0x3E);      /* EM_X86_64 */
    put_u32(file, 1);
    put_u64(file, entry_addr);
    put_u64(file, 64);        /* e_phoff */
    put_u64(file, 0);         /* e_shoff */
    put_u32(file, 0);
    put_u16(file, 64);
    put_u16(file, 56);
    put_u16(file, (uint16_t)nphdr);
    put_u16(file, 0);
    put_u16(file, 0);
    put_u16(file, 0);

    /* PT_LOAD #1：RX */
    put_u32(file, 1);
    put_u32(file, 5); /* R|X */
    put_u64(file, 0);
    put_u64(file, ELF_BASE);
    put_u64(file, ELF_BASE);
    put_u64(file, rx_filesz);
    put_u64(file, rx_filesz);
    put_u64(file, PAGE);
    /* PT_LOAD #2：RW */
    if (rw_size) {
        put_u32(file, 1);
        put_u32(file, 6); /* R|W */
        put_u64(file, rw_file_off);
        put_u64(file, data_vaddr);
        put_u64(file, data_vaddr);
        put_u64(file, rw_size);
        put_u64(file, rw_size);
        put_u64(file, PAGE);
    }
    /* PT_GNU_STACK：不可执行栈 */
    put_u32(file, 0x6474E551);
    put_u32(file, 6);
    put_u64(file, 0);
    put_u64(file, 0);
    put_u64(file, 0);
    put_u64(file, 0);
    put_u64(file, 0);
    put_u64(file, 16);

    while (file->len < text_file_off) gt_buf_u8(file, 0);
    gt_buf_add(file, text->data, text->len);
    if (rw_size) {
        while (file->len < rw_file_off) gt_buf_u8(file, 0);
        gt_buf_add(file, data->data, data->len);
        while (file->len < rw_file_off + (rodata_vaddr - data_vaddr)) gt_buf_u8(file, 0);
        gt_buf_add(file, rodata->data, rodata->len);
    }

    f = fopen(path, "wb");
    if (!f) {
        if (err && errcap) snprintf(err, errcap, "elf-link: 无法写入 %s\n", path);
        goto done;
    }
    if (fwrite(file->data, 1, file->len, f) != file->len) {
        if (err && errcap) snprintf(err, errcap, "elf-link: 写入失败 %s\n", path);
        goto done;
    }
    fclose(f);
    f = NULL;
#if !defined(_WIN32)
    chmod(path, 0755);
#endif
    rc = 0;

done:
    if (f) fclose(f);
    if (file) gt_buf_free(file);
    gt_buf_free(text);
    gt_buf_free(data);
    gt_buf_free(rodata);
    return rc;
}

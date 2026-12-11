#include "gt_obj.h"

#include "gt_x64.h"

#if !defined(_WIN32)
#include <sys/stat.h>
#endif

/* 静态 ELF64 链接器：自有 _start + syscall 直连，不依赖 libc / 系统 ld。
 * 支持任意数量的输入段：TEXT 段进入 RX 段，其余进入 RW 段。 */

#define ELF_BASE 0x400000u
#define PAGE 0x1000u
#define TEXT_FILE_OFF PAGE

static uint32_t align_up(uint32_t v, uint32_t a) {
    return a ? ((v + a - 1) / a) * a : v;
}

static void put_u16(GtBuf *b, uint16_t v) { gt_buf_u16(b, v); }
static void put_u32(GtBuf *b, uint32_t v) { gt_buf_u32(b, v); }
static void put_u64(GtBuf *b, uint64_t v) { gt_buf_u64(b, v); }

int gt_elf_link(const GtObject *o, const char *path, const char *entry, char *err, size_t errcap) {
    uint32_t n, i, r;
    GtBuf *buf[GT_MAX_SECTIONS];
    uint32_t vaddr[GT_MAX_SECTIONS];
    uint32_t secoff[GT_MAX_SECTIONS];
    uint32_t rx_cursor = 0, rw_cursor = 0, rx_size, rw_size;
    uint32_t rx_base, rw_base, rw_file_off;
    int first_text = -1, entry_sec = -1;
    uint32_t entry_off = 0, call_disp_off = 0, entry_addr;
    uint32_t start_off = 0;
    uint32_t nphdr;
    GtBuf *file = NULL;
    FILE *f = NULL;
    int rc = -1;

    if (!o || !path || !entry || o->nsections == 0) {
        if (err && errcap) snprintf(err, errcap, "elf-link: 参数无效\n");
        return -1;
    }
    n = o->nsections;
    memset(buf, 0, sizeof(buf));
    for (i = 0; i < n; i++) {
        buf[i] = gt_buf_new();
        gt_buf_add(buf[i], o->sections[i].buf->data, o->sections[i].buf->len);
        vaddr[i] = 0;
        secoff[i] = 0;
        if (first_text < 0 && (o->sections[i].flags & GT_SEC_TEXT)) first_text = (int)i;
    }
    if (first_text < 0) {
        if (err && errcap) snprintf(err, errcap, "elf-link: 缺少可执行段\n");
        goto done;
    }

    /* _start：call <entry>; mov edi,eax; mov eax,60; syscall; ud2 */
    {
        GtBuf *tb = buf[first_text];
        start_off = (uint32_t)tb->len; /* _start 追加在段尾，入口指向这里 */
        gt_x64_call_rel32(tb, 0);
        call_disp_off = (uint32_t)tb->len - 4;
        gt_x64_mov_rr(tb, GT_X64_MODE_32, GT_RDI, GT_RAX); /* mov edi, eax（main 返回值 → exit 参数） */
        gt_x64_mov_ri(tb, GT_X64_MODE_32, GT_RAX, 60);
        gt_x64_syscall(tb);
        gt_buf_u8(tb, 0x0F);
        gt_buf_u8(tb, 0x0B);
    }

    /* 布局：RX 与 RW 两段 */
    rx_base = ELF_BASE + TEXT_FILE_OFF;
    for (i = 0; i < n; i++) {
        if (o->sections[i].flags & GT_SEC_TEXT) {
            secoff[i] = align_up(rx_cursor, 16);
            vaddr[i] = rx_base + secoff[i];
            rx_cursor = secoff[i] + (uint32_t)buf[i]->len;
        }
    }
    rx_size = rx_cursor;
    rw_base = ELF_BASE + TEXT_FILE_OFF + align_up(rx_size, PAGE);
    for (i = 0; i < n; i++) {
        if (!(o->sections[i].flags & GT_SEC_TEXT)) {
            secoff[i] = align_up(rw_cursor, 16);
            vaddr[i] = rw_base + secoff[i];
            rw_cursor = secoff[i] + (uint32_t)buf[i]->len;
        }
    }
    rw_size = rw_cursor;
    rw_file_off = TEXT_FILE_OFF + align_up(rx_size, PAGE);

    /* 入口符号 */
    {
        const GtSymbol *s = gt_obj_find_symbol(o, entry);
        if (!s || s->kind == GT_SYM_IMPORT || s->section >= n) {
            if (err && errcap) snprintf(err, errcap, "elf-link: 找不到入口 %s\n", entry);
            goto done;
        }
        entry_sec = (int)s->section;
        entry_off = s->offset;
        entry_addr = vaddr[entry_sec] + entry_off;
        {
            int32_t disp = (int32_t)((int64_t)entry_addr - (int64_t)(vaddr[first_text] + call_disp_off + 4));
            memcpy(buf[first_text]->data + call_disp_off, &disp, 4);
        }
    }

    /* 重定位回填 */
    for (r = 0; r < o->nrelocs; r++) {
        const GtReloc *rel = &o->relocs[r];
        const GtSymbol *s = gt_obj_find_symbol(o, rel->sym);
        uint32_t target, site;
        if (!s) {
            if (err && errcap) snprintf(err, errcap, "elf-link: 未定义符号 %s\n", rel->sym);
            goto done;
        }
        if (s->kind == GT_SYM_IMPORT || s->section >= n) {
            if (err && errcap) snprintf(err, errcap, "elf-link: 无法解析符号 %s\n", rel->sym);
            goto done;
        }
        if (rel->section >= n) continue;
        target = vaddr[s->section] + s->offset;
        site = vaddr[rel->section] + rel->offset;
        if (rel->kind == GT_RELOC_REL32) {
            int32_t disp;
            if (rel->offset + 4 > buf[rel->section]->len) {
                if (err && errcap) snprintf(err, errcap, "elf-link: 重定位越界 %s\n", rel->sym);
                goto done;
            }
            disp = (int32_t)((int64_t)target + rel->addend - (int64_t)(site + 4));
            memcpy(buf[rel->section]->data + rel->offset, &disp, 4);
        } else {
            uint64_t va = (uint64_t)target + (uint64_t)rel->addend;
            if (rel->offset + 8 > buf[rel->section]->len) {
                if (err && errcap) snprintf(err, errcap, "elf-link: ABS64 越界 %s\n", rel->sym);
                goto done;
            }
            memcpy(buf[rel->section]->data + rel->offset, &va, 8);
        }
    }

    nphdr = 1 + (rw_size ? 1u : 0u) + 1; /* RX (+RW) + GNU_STACK */
    file = gt_buf_new();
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
    put_u16(file, 2);
    put_u16(file, 0x3E);
    put_u32(file, 1);
    put_u64(file, vaddr[first_text] + start_off); /* 入口 = .text 段尾的 _start */
    put_u64(file, 64);
    put_u64(file, 0);
    put_u32(file, 0);
    put_u16(file, 64);
    put_u16(file, 56);
    put_u16(file, (uint16_t)nphdr);
    put_u16(file, 0);
    put_u16(file, 0);
    put_u16(file, 0);

    put_u32(file, 1); /* PT_LOAD RX */
    put_u32(file, 5);
    put_u64(file, 0);
    put_u64(file, ELF_BASE);
    put_u64(file, ELF_BASE);
    put_u64(file, TEXT_FILE_OFF + rx_size);
    put_u64(file, TEXT_FILE_OFF + rx_size);
    put_u64(file, PAGE);
    if (rw_size) {
        put_u32(file, 1); /* PT_LOAD RW */
        put_u32(file, 6);
        put_u64(file, rw_file_off);
        put_u64(file, rw_base);
        put_u64(file, rw_base);
        put_u64(file, rw_size);
        put_u64(file, rw_size);
        put_u64(file, PAGE);
    }
    put_u32(file, 0x6474E551); /* PT_GNU_STACK (NX) */
    put_u32(file, 6);
    put_u64(file, 0);
    put_u64(file, 0);
    put_u64(file, 0);
    put_u64(file, 0);
    put_u64(file, 0);
    put_u64(file, 16);

    while (file->len < TEXT_FILE_OFF) gt_buf_u8(file, 0);
    for (i = 0; i < n; i++) {
        if (!(o->sections[i].flags & GT_SEC_TEXT)) continue;
        while (file->len < TEXT_FILE_OFF + secoff[i]) gt_buf_u8(file, 0);
        gt_buf_add(file, buf[i]->data, buf[i]->len);
    }
    if (rw_size) {
        while (file->len < rw_file_off) gt_buf_u8(file, 0);
        for (i = 0; i < n; i++) {
            if (o->sections[i].flags & GT_SEC_TEXT) continue;
            while (file->len < rw_file_off + secoff[i]) gt_buf_u8(file, 0);
            gt_buf_add(file, buf[i]->data, buf[i]->len);
        }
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
    for (i = 0; i < n; i++) {
        if (buf[i]) gt_buf_free(buf[i]);
    }
    return rc;
}

/* ---------------- 静态 ELF32 链接器（i386，int 0x80） ---------------- */

#define ELF32_BASE 0x08048000u

int gt_elf_link32(const GtObject *o, const char *path, const char *entry, char *err, size_t errcap) {
    uint32_t n, i, r;
    GtBuf *buf[GT_MAX_SECTIONS];
    uint32_t vaddr[GT_MAX_SECTIONS];
    uint32_t secoff[GT_MAX_SECTIONS];
    uint32_t rx_cursor = 0, rw_cursor = 0, rx_size, rw_size;
    uint32_t rx_base, rw_base, rw_file_off;
    int first_text = -1;
    uint32_t entry_off = 0, call_disp_off = 0, entry_addr;
    uint32_t start_off = 0;
    uint32_t nphdr;
    GtBuf *file = NULL;
    FILE *f = NULL;
    int rc = -1;

    if (!o || !path || !entry || o->nsections == 0) {
        if (err && errcap) snprintf(err, errcap, "elf32-link: 参数无效\n");
        return -1;
    }
    n = o->nsections;
    memset(buf, 0, sizeof(buf));
    for (i = 0; i < n; i++) {
        buf[i] = gt_buf_new();
        gt_buf_add(buf[i], o->sections[i].buf->data, o->sections[i].buf->len);
        vaddr[i] = 0;
        secoff[i] = 0;
        if (first_text < 0 && (o->sections[i].flags & GT_SEC_TEXT)) first_text = (int)i;
    }
    if (first_text < 0) {
        if (err && errcap) snprintf(err, errcap, "elf32-link: 缺少可执行段\n");
        goto done;
    }

    /* _start：call <entry>; mov ebx,eax; mov eax,1; int 0x80; ud2 */
    {
        GtBuf *tb = buf[first_text];
        start_off = (uint32_t)tb->len; /* _start 追加在段尾 */
        gt_x64_call_rel32(tb, 0);
        call_disp_off = (uint32_t)tb->len - 4;
        gt_x64_mov_rr(tb, GT_X64_MODE_32, GT_RBX, GT_RAX);
        gt_x64_mov_ri(tb, GT_X64_MODE_32, GT_RAX, 1);
        gt_x64_int80(tb);
        gt_buf_u8(tb, 0x0F);
        gt_buf_u8(tb, 0x0B);
    }

    rx_base = ELF32_BASE + TEXT_FILE_OFF;
    for (i = 0; i < n; i++) {
        if (o->sections[i].flags & GT_SEC_TEXT) {
            secoff[i] = align_up(rx_cursor, 16);
            vaddr[i] = rx_base + secoff[i];
            rx_cursor = secoff[i] + (uint32_t)buf[i]->len;
        }
    }
    rx_size = rx_cursor;
    rw_base = rx_base + align_up(rx_size, PAGE);
    for (i = 0; i < n; i++) {
        if (!(o->sections[i].flags & GT_SEC_TEXT)) {
            secoff[i] = align_up(rw_cursor, 16);
            vaddr[i] = rw_base + secoff[i];
            rw_cursor = secoff[i] + (uint32_t)buf[i]->len;
        }
    }
    rw_size = rw_cursor;
    rw_file_off = TEXT_FILE_OFF + align_up(rx_size, PAGE);

    {
        const GtSymbol *s = gt_obj_find_symbol(o, entry);
        if (!s || s->kind == GT_SYM_IMPORT || s->section >= n) {
            if (err && errcap) snprintf(err, errcap, "elf32-link: 找不到入口 %s\n", entry);
            goto done;
        }
        entry_off = s->offset;
        entry_addr = vaddr[s->section] + entry_off;
        {
            int32_t disp = (int32_t)((int64_t)entry_addr - (int64_t)(vaddr[first_text] + call_disp_off + 4));
            memcpy(buf[first_text]->data + call_disp_off, &disp, 4);
        }
    }

    for (r = 0; r < o->nrelocs; r++) {
        const GtReloc *rel = &o->relocs[r];
        const GtSymbol *s = gt_obj_find_symbol(o, rel->sym);
        uint32_t target, site;
        if (!s) {
            if (err && errcap) snprintf(err, errcap, "elf32-link: 未定义符号 %s\n", rel->sym);
            goto done;
        }
        if (s->kind == GT_SYM_IMPORT || s->section >= n) {
            if (err && errcap) snprintf(err, errcap, "elf32-link: 无法解析符号 %s\n", rel->sym);
            goto done;
        }
        if (rel->section >= n) continue;
        target = vaddr[s->section] + s->offset;
        site = vaddr[rel->section] + rel->offset;
        if (rel->kind == GT_RELOC_REL32) {
            int32_t disp;
            if (rel->offset + 4 > buf[rel->section]->len) {
                if (err && errcap) snprintf(err, errcap, "elf32-link: 重定位越界 %s\n", rel->sym);
                goto done;
            }
            disp = (int32_t)((int64_t)target + rel->addend - (int64_t)(site + 4));
            memcpy(buf[rel->section]->data + rel->offset, &disp, 4);
        } else if (rel->kind == GT_RELOC_ABS32) {
            uint32_t va = target + (uint32_t)rel->addend;
            if (rel->offset + 4 > buf[rel->section]->len) {
                if (err && errcap) snprintf(err, errcap, "elf32-link: ABS32 越界 %s\n", rel->sym);
                goto done;
            }
            memcpy(buf[rel->section]->data + rel->offset, &va, 4);
        } else {
            if (err && errcap) snprintf(err, errcap, "elf32-link: 不支持 64 位绝对重定位 %s\n", rel->sym);
            goto done;
        }
    }

    nphdr = 1 + (rw_size ? 1u : 0u) + 1;
    file = gt_buf_new();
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
    put_u16(file, 2);
    put_u16(file, 3); /* EM_386 */
    put_u32(file, 1);
    put_u32(file, vaddr[first_text] + start_off); /* 入口 = .text 段尾的 _start */
    put_u32(file, 52); /* e_phoff */
    put_u32(file, 0);
    put_u32(file, 0);
    put_u16(file, 52);
    put_u16(file, 32);
    put_u16(file, (uint16_t)nphdr);
    put_u16(file, 0);
    put_u16(file, 0);
    put_u16(file, 0);

    put_u32(file, 1); /* PT_LOAD RX */
    put_u32(file, 0);
    put_u32(file, ELF32_BASE);
    put_u32(file, ELF32_BASE);
    put_u32(file, TEXT_FILE_OFF + rx_size);
    put_u32(file, TEXT_FILE_OFF + rx_size);
    put_u32(file, 5);
    put_u32(file, PAGE);
    if (rw_size) {
        put_u32(file, 1); /* PT_LOAD RW */
        put_u32(file, rw_file_off);
        put_u32(file, rw_base);
        put_u32(file, rw_base);
        put_u32(file, rw_size);
        put_u32(file, rw_size);
        put_u32(file, 6);
        put_u32(file, PAGE);
    }
    put_u32(file, 0x6474E551); /* PT_GNU_STACK (NX) */
    put_u32(file, 0);
    put_u32(file, 0);
    put_u32(file, 0);
    put_u32(file, 0);
    put_u32(file, 0);
    put_u32(file, 6);
    put_u32(file, 16);

    while (file->len < TEXT_FILE_OFF) gt_buf_u8(file, 0);
    for (i = 0; i < n; i++) {
        if (!(o->sections[i].flags & GT_SEC_TEXT)) continue;
        while (file->len < TEXT_FILE_OFF + secoff[i]) gt_buf_u8(file, 0);
        gt_buf_add(file, buf[i]->data, buf[i]->len);
    }
    if (rw_size) {
        while (file->len < rw_file_off) gt_buf_u8(file, 0);
        for (i = 0; i < n; i++) {
            if (o->sections[i].flags & GT_SEC_TEXT) continue;
            while (file->len < rw_file_off + secoff[i]) gt_buf_u8(file, 0);
            gt_buf_add(file, buf[i]->data, buf[i]->len);
        }
    }

    f = fopen(path, "wb");
    if (!f) {
        if (err && errcap) snprintf(err, errcap, "elf32-link: 无法写入 %s\n", path);
        goto done;
    }
    if (fwrite(file->data, 1, file->len, f) != file->len) {
        if (err && errcap) snprintf(err, errcap, "elf32-link: 写入失败 %s\n", path);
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
    for (i = 0; i < n; i++) {
        if (buf[i]) gt_buf_free(buf[i]);
    }
    return rc;
}

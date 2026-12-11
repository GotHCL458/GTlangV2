#include "gt_obj.h"

GtObject *gt_obj_new(void) {
    return (GtObject *)gt_xcalloc(1, sizeof(GtObject));
}

void gt_obj_free(GtObject *o) {
    uint32_t i;
    if (!o) return;
    for (i = 0; i < o->nsections; i++) gt_buf_free(o->sections[i].buf);
    free(o->syms);
    free(o->relocs);
    free(o);
}

uint32_t gt_obj_add_section(GtObject *o, const char *name, uint32_t flags, uint32_t align) {
    GtSection *s;
    if (o->nsections >= GT_MAX_SECTIONS) return (uint32_t)-1;
    s = &o->sections[o->nsections];
    memset(s, 0, sizeof(*s));
    snprintf(s->name, sizeof(s->name), "%s", name);
    s->flags = flags;
    s->align = align ? align : 1;
    s->buf = gt_buf_new();
    return o->nsections++;
}

uint32_t gt_obj_reserve(GtObject *o, uint32_t sec, uint32_t size) {
    uint32_t off;
    if (sec >= o->nsections) return (uint32_t)-1;
    off = (uint32_t)o->sections[sec].buf->len;
    gt_buf_reserve(o->sections[sec].buf, size);
    memset(o->sections[sec].buf->data + off, 0, size);
    o->sections[sec].buf->len += size;
    return off;
}

void gt_obj_write_bytes(GtObject *o, uint32_t sec, uint32_t off, const void *data, uint32_t size) {
    if (sec >= o->nsections || !data) return;
    if (off + size > o->sections[sec].buf->len) return;
    memcpy(o->sections[sec].buf->data + off, data, size);
}

uint32_t gt_obj_add_symbol(GtObject *o, const char *name, GtSymKind kind, uint32_t sec, uint32_t off,
                           const char *dll) {
    GtSymbol *s;
    if (o->nsyms == o->syms_cap) {
        o->syms_cap = o->syms_cap ? o->syms_cap * 2 : 8;
        o->syms = (GtSymbol *)gt_xrealloc(o->syms, o->syms_cap * sizeof(GtSymbol));
    }
    s = &o->syms[o->nsyms];
    memset(s, 0, sizeof(*s));
    snprintf(s->name, sizeof(s->name), "%s", name ? name : "");
    s->kind = kind;
    s->section = sec;
    s->offset = off;
    if (dll) snprintf(s->dll, sizeof(s->dll), "%s", dll);
    return o->nsyms++;
}

uint32_t gt_obj_add_reloc(GtObject *o, uint32_t sec, uint32_t off, GtRelocKind kind, const char *sym, int32_t addend) {
    GtReloc *r;
    if (o->nrelocs == o->relocs_cap) {
        o->relocs_cap = o->relocs_cap ? o->relocs_cap * 2 : 8;
        o->relocs = (GtReloc *)gt_xrealloc(o->relocs, o->relocs_cap * sizeof(GtReloc));
    }
    r = &o->relocs[o->nrelocs];
    memset(r, 0, sizeof(*r));
    r->section = sec;
    r->offset = off;
    r->kind = kind;
    snprintf(r->sym, sizeof(r->sym), "%s", sym ? sym : "");
    r->addend = addend;
    return o->nrelocs++;
}

const GtSymbol *gt_obj_find_symbol(const GtObject *o, const char *name) {
    uint32_t i;
    for (i = 0; i < o->nsyms; i++) {
        if (strcmp(o->syms[i].name, name) == 0) return &o->syms[i];
    }
    return NULL;
}

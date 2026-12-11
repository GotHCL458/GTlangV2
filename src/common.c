#include "gt_common.h"

static void gt_oom(void) {
    fputs("gtc: out of memory\n", stderr);
    exit(70);
}

void *gt_xmalloc(size_t n) {
    void *p = malloc(n ? n : 1);
    if (!p) gt_oom();
    return p;
}

void *gt_xcalloc(size_t n, size_t size) {
    void *p = calloc(n ? n : 1, size ? size : 1);
    if (!p) gt_oom();
    return p;
}

void *gt_xrealloc(void *p, size_t n) {
    void *q = realloc(p, n ? n : 1);
    if (!q) gt_oom();
    return q;
}

char *gt_xstrdup(const char *s) {
    size_t n = strlen(s) + 1;
    char *p = (char *)gt_xmalloc(n);
    memcpy(p, s, n);
    return p;
}

GtBuf *gt_buf_new(void) {
    GtBuf *b = (GtBuf *)gt_xcalloc(1, sizeof(GtBuf));
    return b;
}

void gt_buf_free(GtBuf *b) {
    if (!b) return;
    free(b->data);
    free(b);
}

void gt_buf_reset(GtBuf *b) {
    b->len = 0;
}

void gt_buf_reserve(GtBuf *b, size_t extra) {
    size_t need = b->len + extra;
    if (need <= b->cap) return;
    size_t cap = b->cap ? b->cap : 64;
    while (cap < need) cap *= 2;
    b->data = (uint8_t *)gt_xrealloc(b->data, cap);
    b->cap = cap;
}

void gt_buf_add(GtBuf *b, const void *data, size_t n) {
    gt_buf_reserve(b, n);
    memcpy(b->data + b->len, data, n);
    b->len += n;
}

void gt_buf_u8(GtBuf *b, uint8_t v) {
    gt_buf_reserve(b, 1);
    b->data[b->len++] = v;
}

void gt_buf_u16(GtBuf *b, uint16_t v) {
    uint8_t t[2];
    t[0] = (uint8_t)(v & 0xFF);
    t[1] = (uint8_t)((v >> 8) & 0xFF);
    gt_buf_add(b, t, 2);
}

void gt_buf_u32(GtBuf *b, uint32_t v) {
    uint8_t t[4];
    t[0] = (uint8_t)(v & 0xFF);
    t[1] = (uint8_t)((v >> 8) & 0xFF);
    t[2] = (uint8_t)((v >> 16) & 0xFF);
    t[3] = (uint8_t)((v >> 24) & 0xFF);
    gt_buf_add(b, t, 4);
}

void gt_buf_u64(GtBuf *b, uint64_t v) {
    gt_buf_u32(b, (uint32_t)(v & 0xFFFFFFFFull));
    gt_buf_u32(b, (uint32_t)((v >> 32) & 0xFFFFFFFFull));
}

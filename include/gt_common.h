#ifndef GT_COMMON_H
#define GT_COMMON_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define GT_UNUSED(x) ((void)(x))
#define GT_ARRAY_LEN(a) ((size_t)(sizeof(a) / sizeof((a)[0])))

/* 动态字节缓冲：编码器/目标文件写出共用 */
typedef struct GtBuf {
    uint8_t *data;
    size_t len;
    size_t cap;
} GtBuf;

GtBuf *gt_buf_new(void);
void gt_buf_free(GtBuf *b);
void gt_buf_reset(GtBuf *b);
void gt_buf_reserve(GtBuf *b, size_t extra);
void gt_buf_add(GtBuf *b, const void *data, size_t n);
void gt_buf_u8(GtBuf *b, uint8_t v);
void gt_buf_u16(GtBuf *b, uint16_t v);
void gt_buf_u32(GtBuf *b, uint32_t v);
void gt_buf_u64(GtBuf *b, uint64_t v);

void *gt_xmalloc(size_t n);
void *gt_xcalloc(size_t n, size_t size);
void *gt_xrealloc(void *p, size_t n);
char *gt_xstrdup(const char *s);

#endif /* GT_COMMON_H */

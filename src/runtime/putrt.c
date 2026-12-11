#include "gt_codegen.h"

#include "gt_x64.h"

/* 字符串 / 整数输出运行时：
 *   __gt_write(buf, len)  写 stdout
 *   __gt_puts(ptr)        NUL 结尾字符串
 *   __gt_puti(v)          十进制整数
 * 入口约定按目标 ABI：SysV64(RDI/RSI)、Win64(RCX/RDX)、i386 cdecl(栈)。 */

typedef struct RtFix {
    uint32_t off;
    uint32_t label;
} RtFix;

typedef struct RtRel {
    uint32_t off;
    uint8_t kind;
    char sym[48];
} RtRel;

typedef struct Rt {
    GtBuf *b;
    GtX64Mode mode;
    GtAbiKind kind;
    int bits;
    uint32_t labels[16];
    uint32_t nlabels;
    RtFix fixes[32];
    uint32_t nfix;
    RtRel rels[16];
    uint32_t nrel;
} Rt;

#define M64 GT_X64_MODE_64
#define M32 GT_X64_MODE_32

static GtMem mm(int base, int32_t disp) {
    GtMem m;
    m.base = base;
    m.index = -1;
    m.scale = 1;
    m.disp = disp;
    m.rip = false;
    return m;
}

static GtMem mxi(int base, int index, int scale, int32_t disp) {
    GtMem m;
    m.base = base;
    m.index = index;
    m.scale = scale;
    m.disp = disp;
    m.rip = false;
    return m;
}

static GtMem mrip(void) { return mxi(-1, -1, 1, 0); }

static uint32_t rlab(Rt *r) { return r->nlabels++; }

static void rbind(Rt *r, uint32_t lab) { r->labels[lab] = (uint32_t)r->b->len; }

static void rfix(Rt *r, uint32_t off, uint32_t lab) {
    r->fixes[r->nfix].off = off;
    r->fixes[r->nfix].label = lab;
    r->nfix++;
}

static void rjmp(Rt *r, uint32_t lab) {
    gt_x64_jmp_rel32(r->b, 0);
    rfix(r, (uint32_t)r->b->len - 4, lab);
}

static void rjcc(Rt *r, GtCond c, uint32_t lab) {
    gt_x64_jcc_rel32(r->b, c, 0);
    rfix(r, (uint32_t)r->b->len - 4, lab);
}

static void rrel(Rt *r, uint32_t off, GtRelocKind kind, const char *sym) {
    r->rels[r->nrel].off = off;
    r->rels[r->nrel].kind = (uint8_t)kind;
    snprintf(r->rels[r->nrel].sym, sizeof(r->rels[r->nrel].sym), "%s", sym);
    r->nrel++;
}

/* 内部调用 __gt_write（REL32，链接器解析同名符号） */
static void call_write(Rt *r) {
    gt_x64_call_rel32(r->b, 0);
    rrel(r, (uint32_t)r->b->len - 4, GT_RELOC_REL32, "__gt_write");
}

static void rt_init(Rt *r, const GtAbi *abi) {
    memset(r, 0, sizeof(*r));
    r->b = gt_buf_new();
    r->mode = (abi->bits == 32) ? M32 : M64;
    r->kind = abi->kind;
    r->bits = abi->bits;
}

static void emit_write(Rt *r) {
    GtBuf *b = r->b;
    if (r->kind == GT_ABI_SYSV64) {
        gt_x64_mov_rr(b, M64, GT_RDX, GT_RSI);
        gt_x64_mov_rr(b, M64, GT_RSI, GT_RDI);
        gt_x64_mov_ri(b, M32, GT_RDI, 1);
        gt_x64_mov_ri(b, M32, GT_RAX, 1);
        gt_x64_syscall(b);
        gt_x64_ret(b);
        return;
    }
    if (r->kind == GT_ABI_SYSV32) {
        GtMem mb = mm(GT_RSP, 8);
        GtMem ml = mm(GT_RSP, 12);
        gt_x64_push(b, M32, GT_RBX);
        gt_x64_mov_r_m(b, M32, GT_RCX, &mb, 8);
        gt_x64_mov_r_m(b, M32, GT_RDX, &ml, 8);
        gt_x64_mov_ri(b, M32, GT_RBX, 1);
        gt_x64_mov_ri(b, M32, GT_RAX, 4);
        gt_x64_int80(b);
        gt_x64_pop(b, M32, GT_RBX);
        gt_x64_ret(b);
        return;
    }
    if (r->kind == GT_ABI_WIN64) {
        GtMem sbuf = mm(GT_RSP, 0x30);
        GtMem slen = mm(GT_RSP, 0x38);
        GtMem swr = mm(GT_RSP, 0x28);
        GtMem fifth = mm(GT_RSP, 0x20);
        GtMem ripm = mrip();
        ripm.rip = true;
        gt_x64_alu_ri(b, M64, GT_ALU_SUB, GT_RSP, 0x48);
        gt_x64_mov_m_r(b, M64, &sbuf, GT_RCX, 8);
        gt_x64_mov_m_r(b, M64, &slen, GT_RDX, 8);
        gt_x64_mov_ri(b, M32, GT_RCX, (uint64_t)(int64_t)-11);
        gt_x64_call_mem(b, M64, &ripm);
        rrel(r, (uint32_t)b->len - 4, GT_RELOC_REL32, "__imp_GetStdHandle");
        gt_x64_mov_rr(b, M64, GT_RCX, GT_RAX);
        gt_x64_mov_r_m(b, M64, GT_RDX, &sbuf, 8);
        gt_x64_mov_r_m(b, M64, GT_R8, &slen, 8);
        gt_x64_lea(b, M64, GT_R9, &swr);
        gt_x64_mov_m_imm32(b, M64, &fifth, 0, 8);
        gt_x64_call_mem(b, M64, &ripm);
        rrel(r, (uint32_t)b->len - 4, GT_RELOC_REL32, "__imp_WriteFile");
        gt_x64_alu_ri(b, M64, GT_ALU_ADD, GT_RSP, 0x48);
        gt_x64_ret(b);
        return;
    }
    /* Win32：cdecl 调用 stdcall 导入，压栈顺序 5..1 */
    {
        GtMem len20 = mm(GT_RSP, 20);
        GtMem buf20 = mm(GT_RSP, 20);
        GtMem absm = mm(-1, 0);
        gt_x64_push(b, M32, GT_RBX);
        gt_x64_push_imm(b, -11);
        gt_x64_call_mem(b, M32, &absm);
        rrel(r, (uint32_t)b->len - 4, GT_RELOC_ABS32, "__imp_GetStdHandle");
        gt_x64_mov_rr(b, M32, GT_RBX, GT_RAX);
        gt_x64_push_imm(b, 0);
        gt_x64_push_imm(b, 0);
        rrel(r, (uint32_t)b->len - 4, GT_RELOC_ABS32, "__gt_written");
        gt_x64_push_mem(b, M32, &len20);
        gt_x64_push_mem(b, M32, &buf20);
        gt_x64_push(b, M32, GT_RBX);
        gt_x64_call_mem(b, M32, &absm);
        rrel(r, (uint32_t)b->len - 4, GT_RELOC_ABS32, "__imp_WriteFile");
        gt_x64_pop(b, M32, GT_RBX);
        gt_x64_ret(b);
    }
}

static void emit_puts(Rt *r) {
    GtBuf *b = r->b;
    uint32_t L = rlab(r), D = rlab(r);
    if (r->bits == 64) {
        if (r->kind == GT_ABI_WIN64) {
            gt_x64_alu_ri(b, M64, GT_ALU_SUB, GT_RSP, 0x28);
            gt_x64_mov_rr(b, M64, GT_R11, GT_RCX);
            gt_x64_mov_ri(b, M32, GT_RDX, 0);
            rbind(r, L);
            GtMem scan = mxi(GT_R11, GT_RDX, 1, 0);
            gt_x64_movzx_r_m(b, M64, GT_RAX, &scan, 1);
            gt_x64_test_rr(b, M32, GT_RAX, GT_RAX);
            rjcc(r, GT_CC_E, D);
            gt_x64_alu_ri(b, M64, GT_ALU_ADD, GT_RDX, 1);
            rjmp(r, L);
            rbind(r, D);
            gt_x64_mov_rr(b, M64, GT_RCX, GT_R11);
            call_write(r);
            gt_x64_alu_ri(b, M64, GT_ALU_ADD, GT_RSP, 0x28);
            gt_x64_ret(b);
        } else {
            gt_x64_mov_rr(b, M64, GT_RSI, GT_RDI);
            gt_x64_mov_ri(b, M32, GT_RDX, 0);
            rbind(r, L);
            GtMem scan = mxi(GT_RSI, GT_RDX, 1, 0);
            gt_x64_movzx_r_m(b, M64, GT_RAX, &scan, 1);
            gt_x64_test_rr(b, M32, GT_RAX, GT_RAX);
            rjcc(r, GT_CC_E, D);
            gt_x64_alu_ri(b, M64, GT_ALU_ADD, GT_RDX, 1);
            rjmp(r, L);
            rbind(r, D);
            gt_x64_mov_rr(b, M64, GT_RDI, GT_RSI);
            gt_x64_mov_rr(b, M64, GT_RSI, GT_RDX);
            call_write(r);
            gt_x64_ret(b);
        }
        return;
    }
    /* 32 位：参数在 [esp+4] */
    {
        GtMem arg = mm(GT_RSP, 4);
        gt_x64_mov_r_m(b, M32, GT_RCX, &arg, 8);
        gt_x64_mov_ri(b, M32, GT_RDX, 0);
        rbind(r, L);
        GtMem scan = mxi(GT_RCX, GT_RDX, 1, 0);
        gt_x64_movzx_r_m(b, M32, GT_RAX, &scan, 1);
        gt_x64_test_rr(b, M32, GT_RAX, GT_RAX);
        rjcc(r, GT_CC_E, D);
        gt_x64_alu_ri(b, M32, GT_ALU_ADD, GT_RDX, 1);
        rjmp(r, L);
        rbind(r, D);
        gt_x64_push(b, M32, GT_RDX);
        gt_x64_push(b, M32, GT_RCX);
        call_write(r);
        gt_x64_alu_ri(b, M32, GT_ALU_ADD, GT_RSP, 8);
        gt_x64_ret(b);
    }
}

static void emit_puti(Rt *r) {
    GtBuf *b = r->b;
    uint32_t P = rlab(r), L = rlab(r), W = rlab(r);
    if (r->bits == 64) {
        GtMem end = mm(GT_RSP, 0x60);
        GtMem dig = mm(GT_R11, 0);
        uint32_t frame = (r->kind == GT_ABI_WIN64) ? 0x78u : 0x68u;
        gt_x64_alu_ri(b, M64, GT_ALU_SUB, GT_RSP, (int32_t)frame);
        if (r->kind == GT_ABI_WIN64) {
            gt_x64_mov_rr(b, M64, GT_RAX, GT_RCX);
        } else {
            gt_x64_mov_rr(b, M64, GT_RAX, GT_RDI);
        }
        gt_x64_mov_ri(b, M64, GT_R10, 10);
        gt_x64_alu_rr(b, M64, GT_ALU_XOR, GT_R8, GT_R8);
        gt_x64_test_rr(b, M64, GT_RAX, GT_RAX);
        rjcc(r, GT_CC_NS, P);
        gt_x64_neg(b, M64, GT_RAX);
        gt_x64_mov_ri(b, M64, GT_R8, 1);
        rbind(r, P);
        gt_x64_lea(b, M64, GT_R11, &end);
        rbind(r, L);
        gt_x64_cqo(b, M64);
        gt_x64_idiv(b, M64, GT_R10);
        gt_x64_alu_ri(b, M64, GT_ALU_ADD, GT_RDX, 48);
        gt_x64_alu_ri(b, M64, GT_ALU_SUB, GT_R11, 1);
        gt_x64_mov_m_r(b, M64, &dig, GT_RDX, 1);
        gt_x64_test_rr(b, M64, GT_RAX, GT_RAX);
        rjcc(r, GT_CC_NE, L);
        gt_x64_test_rr(b, M64, GT_R8, GT_R8);
        rjcc(r, GT_CC_E, W);
        gt_x64_alu_ri(b, M64, GT_ALU_SUB, GT_R11, 1);
        gt_x64_mov_ri(b, M32, GT_RAX, 45);
        gt_x64_mov_m_r(b, M64, &dig, GT_RAX, 1);
        rbind(r, W);
        gt_x64_lea(b, M64, GT_RDX, &end);
        gt_x64_alu_rr(b, M64, GT_ALU_SUB, GT_RDX, GT_R11);
        if (r->kind == GT_ABI_WIN64) {
            gt_x64_mov_rr(b, M64, GT_RCX, GT_R11);
        } else {
            gt_x64_mov_rr(b, M64, GT_RDI, GT_R11);
            gt_x64_mov_rr(b, M64, GT_RSI, GT_RDX);
        }
        call_write(r);
        gt_x64_alu_ri(b, M64, GT_ALU_ADD, GT_RSP, (int32_t)frame);
        gt_x64_ret(b);
        return;
    }
    /* 32 位：缓冲区 32B(0..31) + 除数(32) + 负号标志(36) + 写入位置(40) */
    {
        GtMem arg = mm(GT_RSP, 72);
        GtMem divm = mm(GT_RSP, 32);
        GtMem negm = mm(GT_RSP, 36);
        GtMem idxm = mm(GT_RSP, 40);
        GtMem digm = mxi(GT_RSP, GT_RCX, 1, 0);
        gt_x64_push(b, M32, GT_RBX);
        gt_x64_alu_ri(b, M32, GT_ALU_SUB, GT_RSP, 64);
        gt_x64_mov_r_m(b, M32, GT_RAX, &arg, 8);
        gt_x64_mov_m_imm32(b, M32, &divm, 10, 4);
        gt_x64_mov_m_imm32(b, M32, &negm, 0, 4);
        gt_x64_mov_m_imm32(b, M32, &idxm, 32, 4);
        gt_x64_test_rr(b, M32, GT_RAX, GT_RAX);
        rjcc(r, GT_CC_NS, P);
        gt_x64_neg(b, M32, GT_RAX);
        gt_x64_mov_m_imm32(b, M32, &negm, 1, 4);
        rbind(r, P);
        rbind(r, L);
        gt_x64_cqo(b, M32);
        gt_x64_idiv_m(b, M32, &divm);
        gt_x64_alu_ri(b, M32, GT_ALU_ADD, GT_RDX, 48);
        gt_x64_mov_r_m(b, M32, GT_RCX, &idxm, 4);
        gt_x64_alu_ri(b, M32, GT_ALU_SUB, GT_RCX, 1);
        gt_x64_mov_m_r(b, M32, &idxm, GT_RCX, 4);
        gt_x64_mov_m_r(b, M32, &digm, GT_RDX, 1);
        gt_x64_test_rr(b, M32, GT_RAX, GT_RAX);
        rjcc(r, GT_CC_NE, L);
        gt_x64_mov_r_m(b, M32, GT_RCX, &negm, 4);
        gt_x64_test_rr(b, M32, GT_RCX, GT_RCX);
        rjcc(r, GT_CC_E, W);
        gt_x64_mov_r_m(b, M32, GT_RCX, &idxm, 4);
        gt_x64_alu_ri(b, M32, GT_ALU_SUB, GT_RCX, 1);
        gt_x64_mov_m_r(b, M32, &idxm, GT_RCX, 4);
        gt_x64_mov_ri(b, M32, GT_RDX, 45);
        gt_x64_mov_m_r(b, M32, &digm, GT_RDX, 1);
        rbind(r, W);
        gt_x64_mov_r_m(b, M32, GT_RCX, &idxm, 4);
        gt_x64_mov_ri(b, M32, GT_RDX, 32);
        gt_x64_alu_rr(b, M32, GT_ALU_SUB, GT_RDX, GT_RCX);
        gt_x64_lea(b, M32, GT_RAX, &digm);
        gt_x64_push(b, M32, GT_RDX);
        gt_x64_push(b, M32, GT_RAX);
        call_write(r);
        gt_x64_alu_ri(b, M32, GT_ALU_ADD, GT_RSP, 8);
        gt_x64_alu_ri(b, M32, GT_ALU_ADD, GT_RSP, 64);
        gt_x64_pop(b, M32, GT_RBX);
        gt_x64_ret(b);
    }
}

static int find_section(const GtObject *o, const char *name) {
    uint32_t i;
    for (i = 0; i < o->nsections; i++) {
        if (strcmp(o->sections[i].name, name) == 0) return (int)i;
    }
    return -1;
}

static void finish_fn(Rt *r, GtObject *obj, const char *name) {
    uint32_t off, i;
    /* 局部标签回填 */
    for (i = 0; i < r->nfix; i++) {
        int32_t disp = (int32_t)r->labels[r->fixes[i].label] - (int32_t)(r->fixes[i].off + 4);
        memcpy(r->b->data + r->fixes[i].off, &disp, 4);
    }
    off = gt_obj_reserve(obj, 0, (uint32_t)r->b->len);
    gt_obj_write_bytes(obj, 0, off, r->b->data, (uint32_t)r->b->len);
    for (i = 0; i < r->nrel; i++) {
        gt_obj_add_reloc(obj, 0, off + r->rels[i].off, (GtRelocKind)r->rels[i].kind, r->rels[i].sym, 0);
    }
    gt_obj_add_symbol(obj, name, GT_SYM_GLOBAL, 0, off, NULL);
}

void gt_rt_add_puts(GtObject *obj, const GtAbi *abi) {
    Rt r;
    if (!obj || !abi || obj->nsections == 0) return;

    rt_init(&r, abi);
    emit_write(&r);
    finish_fn(&r, obj, "__gt_write");
    gt_buf_free(r.b);

    rt_init(&r, abi);
    emit_puts(&r);
    finish_fn(&r, obj, "__gt_puts");
    gt_buf_free(r.b);

    rt_init(&r, abi);
    emit_puti(&r);
    finish_fn(&r, obj, "__gt_puti");
    gt_buf_free(r.b);

    if (abi->kind == GT_ABI_WIN32) {
        int ds = find_section(obj, ".data");
        uint32_t off;
        if (ds < 0) ds = (int)gt_obj_add_section(obj, ".data", GT_SEC_DATA, 8);
        off = gt_obj_reserve(obj, (uint32_t)ds, 8);
        gt_obj_add_symbol(obj, "__gt_written", GT_SYM_LOCAL, (uint32_t)ds, off, NULL);
    }
    if (abi->kind == GT_ABI_WIN64 || abi->kind == GT_ABI_WIN32) {
        if (!gt_obj_find_symbol(obj, "__imp_GetStdHandle")) {
            gt_obj_add_symbol(obj, "__imp_GetStdHandle", GT_SYM_IMPORT, 0, 0, "kernel32.dll");
        }
        if (!gt_obj_find_symbol(obj, "__imp_WriteFile")) {
            gt_obj_add_symbol(obj, "__imp_WriteFile", GT_SYM_IMPORT, 0, 0, "kernel32.dll");
        }
    }
}

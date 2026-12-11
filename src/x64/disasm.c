#include "gt_x64.h"

typedef struct D {
    const uint8_t *code;
    size_t len;
    size_t i;
    GtX64Mode mode;
    char *out;
    size_t cap;
    bool bad;
    bool rexw;
    int rexr;
    int rexx;
    int rexb;
    int opsize; /* 自然操作数宽度：REX.W=8，否则 4 */
} D;

static const char *const k_r64[16] = {"rax", "rcx", "rdx", "rbx", "rsp", "rbp", "rsi", "rdi",
                                      "r8",  "r9",  "r10", "r11", "r12", "r13", "r14", "r15"};
static const char *const k_r32[16] = {"eax", "ecx", "edx",  "ebx",  "esp",  "ebp",  "esi",  "edi",
                                      "r8d", "r9d", "r10d", "r11d", "r12d", "r13d", "r14d", "r15d"};
static const char *const k_r16[16] = {"ax",  "cx",  "dx",   "bx",   "sp",   "bp",   "si",   "di",
                                      "r8w", "r9w", "r10w", "r11w", "r12w", "r13w", "r14w", "r15w"};
static const char *const k_r8[16] = {"al",  "cl",  "dl",   "bl",   "spl",  "bpl",  "sil",  "dil",
                                     "r8b", "r9b", "r10b", "r11b", "r12b", "r13b", "r14b", "r15b"};
static const char *const k_cc[16] = {"o", "no", "b",  "ae", "e",  "ne", "be", "a",
                                     "s", "ns", "p",  "np", "l",  "ge", "le", "g"};
static const char *const k_shift[8] = {"rol", "ror", "rcl", "rcr", "shl", "shr", "sal", "sar"};

static const char *reg_name(int r, int size, GtX64Mode m) {
    if (r < 0 || r > 15) return "?";
    if (m == GT_X64_MODE_32 && r > 7) return "?";
    switch (size) {
    case 1: return k_r8[r];
    case 2: return k_r16[r];
    case 4: return k_r32[r];
    default: return m == GT_X64_MODE_64 ? k_r64[r] : k_r32[r];
    }
}

static bool rd8(D *d, uint8_t *v) {
    if (d->i >= d->len) {
        d->bad = true;
        return false;
    }
    *v = d->code[d->i++];
    return true;
}

static bool rd32(D *d, uint32_t *v) {
    if (d->i + 4 > d->len) {
        d->bad = true;
        return false;
    }
    *v = (uint32_t)d->code[d->i] | ((uint32_t)d->code[d->i + 1] << 8) | ((uint32_t)d->code[d->i + 2] << 16) |
         ((uint32_t)d->code[d->i + 3] << 24);
    d->i += 4;
    return true;
}

static bool rd64(D *d, uint64_t *v) {
    uint32_t lo, hi;
    if (!rd32(d, &lo) || !rd32(d, &hi)) return false;
    *v = (uint64_t)lo | ((uint64_t)hi << 32);
    return true;
}

static void append_disp(char *buf, size_t cap, int32_t disp, bool force) {
    size_t used = strlen(buf);
    if (used >= cap) return;
    if (disp == 0 && !force) return;
    if (disp < 0) {
        snprintf(buf + used, cap - used, "-0x%x", (unsigned)(-(int64_t)disp));
    } else {
        snprintf(buf + used, cap - used, "+0x%x", (unsigned)disp);
    }
}

static bool decode_mem(D *d, int mod, int rm_low, char *buf, size_t cap) {
    char base_s[16] = "";
    char idx_s[16] = "";
    int32_t disp = 0;
    bool have_base = false;
    bool have_index = false;
    bool force_disp = false;

    if (mod == 0 && rm_low == 5 && d->mode == GT_X64_MODE_64) {
        uint32_t v;
        if (!rd32(d, &v)) return false;
        snprintf(buf, cap, "[rip%+d]", (int32_t)v);
        return true;
    }
    if (rm_low == 4) {
        uint8_t sib;
        int scale;
        int idx;
        int base_low;
        if (!rd8(d, &sib)) return false;
        scale = sib >> 6;
        idx = ((sib >> 3) & 7) | (d->rexx << 3);
        base_low = sib & 7;
        if (mod == 0 && base_low == 5) {
            uint32_t v;
            if (!rd32(d, &v)) return false;
            disp = (int32_t)v;
            force_disp = true;
            have_base = false;
        } else {
            snprintf(base_s, sizeof(base_s), "%s", reg_name(base_low | (d->rexb << 3), 0, d->mode));
            have_base = true;
        }
        if (!(idx == 4 && d->rexx == 0)) {
            snprintf(idx_s, sizeof(idx_s), "%s*%d", reg_name(idx, 0, d->mode), 1 << scale);
            have_index = true;
        }
    } else {
        snprintf(base_s, sizeof(base_s), "%s", reg_name(rm_low | (d->rexb << 3), 0, d->mode));
        have_base = true;
    }

    if (mod == 1) {
        uint8_t v;
        if (!rd8(d, &v)) return false;
        disp = (int8_t)v;
    } else if (mod == 2) {
        uint32_t v;
        if (!rd32(d, &v)) return false;
        disp = (int32_t)v;
    }

    buf[0] = '\0';
    snprintf(buf, cap, "[");
    if (have_base) {
        strncat(buf, base_s, cap - strlen(buf) - 1);
    }
    if (have_index) {
        if (have_base) strncat(buf, "+", cap - strlen(buf) - 1);
        strncat(buf, idx_s, cap - strlen(buf) - 1);
    }
    append_disp(buf, cap, disp, force_disp || (!have_base && !have_index));
    strncat(buf, "]", cap - strlen(buf) - 1);
    return true;
}

static bool read_modrm(D *d, int *reg_field, int *rm_reg, char *rm_text, size_t cap, bool *is_reg) {
    uint8_t b;
    int mod;
    if (!rd8(d, &b)) return false;
    mod = (b >> 6) & 3;
    *reg_field = ((b >> 3) & 7) | (d->rexr << 3);
    if (mod == 3) {
        *is_reg = true;
        *rm_reg = (b & 7) | (d->rexb << 3);
        if (cap) rm_text[0] = '\0';
        return true;
    }
    *is_reg = false;
    *rm_reg = -1;
    return decode_mem(d, mod, b & 7, rm_text, cap);
}

static void fmt_rel(char *buf, size_t cap, int32_t rel) {
    if (rel < 0) {
        snprintf(buf, cap, "-0x%x", (unsigned)(-(int64_t)rel));
    } else {
        snprintf(buf, cap, "+0x%x", (unsigned)rel);
    }
}

size_t gt_x64_disasm(const uint8_t *code, size_t len, GtX64Mode mode, char *out, size_t cap) {
    D d;
    uint8_t op;
    if (!code || len == 0 || !out || cap == 0) return 0;
    memset(&d, 0, sizeof(d));
    d.code = code;
    d.len = len;
    d.mode = mode;
    d.out = out;
    d.cap = cap;
    out[0] = '\0';

    if (mode == GT_X64_MODE_64 && (code[0] & 0xF0) == 0x40) {
        uint8_t r = code[d.i++];
        d.rexw = (r & 8) != 0;
        d.rexr = (r >> 2) & 1;
        d.rexx = (r >> 1) & 1;
        d.rexb = r & 1;
    }
    d.opsize = d.rexw ? 8 : 4;
    if (!rd8(&d, &op)) return 0;

    switch (op) {
    case 0x90:
        snprintf(out, cap, "nop");
        break;
    case 0xC3:
        snprintf(out, cap, "ret");
        break;
    case 0xC2: {
        uint8_t lo, hi;
        if (!rd8(&d, &lo) || !rd8(&d, &hi)) return 0;
        snprintf(out, cap, "ret 0x%x", (unsigned)(lo | (hi << 8)));
        break;
    }
    case 0x99:
        snprintf(out, cap, "%s", d.rexw ? "cqo" : "cdq");
        break;
    case 0x50:
    case 0x51:
    case 0x52:
    case 0x53:
    case 0x54:
    case 0x55:
    case 0x56:
    case 0x57:
        snprintf(out, cap, "push %s", reg_name((op - 0x50) | (d.rexb << 3), 0, mode));
        break;
    case 0x58:
    case 0x59:
    case 0x5A:
    case 0x5B:
    case 0x5C:
    case 0x5D:
    case 0x5E:
    case 0x5F:
        snprintf(out, cap, "pop %s", reg_name((op - 0x58) | (d.rexb << 3), 0, mode));
        break;
    case 0xE8:
    case 0xE9: {
        uint32_t v;
        char rel[32];
        if (!rd32(&d, &v)) return 0;
        fmt_rel(rel, sizeof(rel), (int32_t)v);
        snprintf(out, cap, "%s %s", op == 0xE8 ? "call" : "jmp", rel);
        break;
    }
    case 0xB8:
    case 0xB9:
    case 0xBA:
    case 0xBB:
    case 0xBC:
    case 0xBD:
    case 0xBE:
    case 0xBF: {
        int reg = (op - 0xB8) | (d.rexb << 3);
        if (d.rexw) {
            uint64_t v;
            if (!rd64(&d, &v)) return 0;
            snprintf(out, cap, "mov %s, 0x%llx", reg_name(reg, d.opsize, mode), (unsigned long long)v);
        } else {
            uint32_t v;
            if (!rd32(&d, &v)) return 0;
            snprintf(out, cap, "mov %s, 0x%x", reg_name(reg, d.opsize, mode), (unsigned)v);
        }
        break;
    }
    case 0x89:
    case 0x8B: {
        int reg_field, rm_reg;
        char mem[64];
        bool is_reg = false;
        if (!read_modrm(&d, &reg_field, &rm_reg, mem, sizeof(mem), &is_reg)) return 0;
        if (is_reg) {
            const char *dst = op == 0x8B ? reg_name(reg_field, d.opsize, mode) : reg_name(rm_reg, d.opsize, mode);
            const char *src = op == 0x8B ? reg_name(rm_reg, d.opsize, mode) : reg_name(reg_field, d.opsize, mode);
            snprintf(out, cap, "mov %s, %s", dst, src);
        } else if (op == 0x8B) {
            snprintf(out, cap, "mov %s, %s", reg_name(reg_field, d.opsize, mode), mem);
        } else {
            snprintf(out, cap, "mov %s, %s", mem, reg_name(reg_field, d.opsize, mode));
        }
        break;
    }
    case 0x8D: {
        int reg_field, rm_reg;
        char mem[64];
        bool is_reg = false;
        if (!read_modrm(&d, &reg_field, &rm_reg, mem, sizeof(mem), &is_reg)) return 0;
        if (is_reg) {
            snprintf(out, cap, "lea %s, %s", reg_name(reg_field, d.opsize, mode), reg_name(rm_reg, d.opsize, mode));
        } else {
            snprintf(out, cap, "lea %s, %s", reg_name(reg_field, d.opsize, mode), mem);
        }
        break;
    }
    case 0x01:
    case 0x09:
    case 0x21:
    case 0x29:
    case 0x31:
    case 0x39:
    case 0x85: {
        const char *name;
        int reg_field, rm_reg;
        char mem[64];
        bool is_reg = false;
        switch (op) {
        case 0x01: name = "add"; break;
        case 0x09: name = "or"; break;
        case 0x21: name = "and"; break;
        case 0x29: name = "sub"; break;
        case 0x31: name = "xor"; break;
        case 0x39: name = "cmp"; break;
        default: name = "test"; break;
        }
        if (!read_modrm(&d, &reg_field, &rm_reg, mem, sizeof(mem), &is_reg)) return 0;
        if (is_reg) {
            snprintf(out, cap, "%s %s, %s", name, reg_name(rm_reg, d.opsize, mode),
                     reg_name(reg_field, d.opsize, mode));
        } else {
            snprintf(out, cap, "%s %s, %s", name, mem, reg_name(reg_field, d.opsize, mode));
        }
        break;
    }
    case 0x81:
    case 0xF7:
    case 0x69:
    case 0xC1: {
        int reg_field, rm_reg;
        char mem[64];
        bool is_reg = false;
        int digit;
        if (!read_modrm(&d, &reg_field, &rm_reg, mem, sizeof(mem), &is_reg)) return 0;
        digit = reg_field & 7;
        if (op == 0xC1) {
            uint8_t imm;
            const char *name = k_shift[digit & 7];
            if (!rd8(&d, &imm)) return 0;
            if (is_reg) snprintf(out, cap, "%s %s, 0x%x", name, reg_name(rm_reg, d.opsize, mode), (unsigned)imm);
            else snprintf(out, cap, "%s %s, 0x%x", name, mem, (unsigned)imm);
        } else if (op == 0x69) {
            uint32_t imm;
            if (!rd32(&d, &imm)) return 0;
            if (is_reg)
                snprintf(out, cap, "imul %s, %s, 0x%x", reg_name(reg_field, d.opsize, mode),
                         reg_name(rm_reg, d.opsize, mode), (unsigned)imm);
            else
                snprintf(out, cap, "imul %s, %s, 0x%x", reg_name(reg_field, d.opsize, mode), mem, (unsigned)imm);
        } else if (op == 0xF7) {
            if (digit == 7) {
                if (is_reg) snprintf(out, cap, "idiv %s", reg_name(rm_reg, d.opsize, mode));
                else snprintf(out, cap, "idiv %s", mem);
            } else {
                uint32_t imm;
                if (!rd32(&d, &imm)) return 0;
                if (is_reg) snprintf(out, cap, "test %s, 0x%x", reg_name(rm_reg, d.opsize, mode), (unsigned)imm);
                else snprintf(out, cap, "test %s, 0x%x", mem, (unsigned)imm);
            }
        } else {
            static const char *const alu[8] = {"add", "or", 0, 0, "and", "sub", "xor", "cmp"};
            uint32_t imm;
            const char *name = alu[digit & 7];
            if (!name) {
                d.bad = true;
                return 0;
            }
            if (!rd32(&d, &imm)) return 0;
            if (is_reg) snprintf(out, cap, "%s %s, 0x%x", name, reg_name(rm_reg, d.opsize, mode), (unsigned)imm);
            else snprintf(out, cap, "%s %s, 0x%x", name, mem, (unsigned)imm);
        }
        break;
    }
    case 0xD3: {
        int reg_field, rm_reg;
        char mem[64];
        bool is_reg = false;
        const char *name;
        if (!read_modrm(&d, &reg_field, &rm_reg, mem, sizeof(mem), &is_reg)) return 0;
        name = k_shift[reg_field & 7];
        if (is_reg) snprintf(out, cap, "%s %s, cl", name, reg_name(rm_reg, d.opsize, mode));
        else snprintf(out, cap, "%s %s, cl", name, mem);
        break;
    }
    case 0x0F: {
        uint8_t op2;
        if (!rd8(&d, &op2)) return 0;
        if (op2 == 0x05) {
            snprintf(out, cap, "syscall");
        } else if (op2 >= 0x80 && op2 <= 0x8F) {
            uint32_t v;
            char rel[32];
            if (!rd32(&d, &v)) return 0;
            fmt_rel(rel, sizeof(rel), (int32_t)v);
            snprintf(out, cap, "j%s %s", k_cc[op2 & 0xF], rel);
        } else if (op2 >= 0x90 && op2 <= 0x9F) {
            int reg_field, rm_reg;
            char mem[64];
            bool is_reg = false;
            if (!read_modrm(&d, &reg_field, &rm_reg, mem, sizeof(mem), &is_reg)) return 0;
            snprintf(out, cap, "set%s %s", k_cc[op2 & 0xF], is_reg ? reg_name(rm_reg, 1, mode) : mem);
        } else if (op2 >= 0x40 && op2 <= 0x4F) {
            int reg_field, rm_reg;
            char mem[64];
            bool is_reg = false;
            if (!read_modrm(&d, &reg_field, &rm_reg, mem, sizeof(mem), &is_reg)) return 0;
            if (is_reg) snprintf(out, cap, "cmov%s %s, %s", k_cc[op2 & 0xF], reg_name(reg_field, d.opsize, mode),
                                 reg_name(rm_reg, d.opsize, mode));
            else snprintf(out, cap, "cmov%s %s, %s", k_cc[op2 & 0xF], reg_name(reg_field, d.opsize, mode), mem);
        } else if (op2 == 0xAF) {
            int reg_field, rm_reg;
            char mem[64];
            bool is_reg = false;
            if (!read_modrm(&d, &reg_field, &rm_reg, mem, sizeof(mem), &is_reg)) return 0;
            if (is_reg) snprintf(out, cap, "imul %s, %s", reg_name(reg_field, d.opsize, mode),
                                 reg_name(rm_reg, d.opsize, mode));
            else snprintf(out, cap, "imul %s, %s", reg_name(reg_field, d.opsize, mode), mem);
        } else if (op2 == 0xB6 || op2 == 0xB7 || op2 == 0xBE || op2 == 0xBF) {
            int reg_field, rm_reg;
            char mem[64];
            bool is_reg = false;
            int src_size = (op2 == 0xB6 || op2 == 0xBE) ? 1 : 2;
            const char *name = (op2 == 0xB6 || op2 == 0xB7) ? "movzx" : "movsx";
            if (!read_modrm(&d, &reg_field, &rm_reg, mem, sizeof(mem), &is_reg)) return 0;
            if (is_reg) snprintf(out, cap, "%s %s, %s", name, reg_name(reg_field, d.opsize, mode),
                                 reg_name(rm_reg, src_size, mode));
            else snprintf(out, cap, "%s %s, %s", name, reg_name(reg_field, d.opsize, mode), mem);
        } else {
            d.bad = true;
        }
        break;
    }
    default:
        d.bad = true;
        break;
    }

    if (d.bad) return 0;
    return d.i;
}

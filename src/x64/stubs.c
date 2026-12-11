#include "gt_x64.h"

/* 预编码机器码桩：
 * 只用编码器支持的指令形态编码；stub 的合法性由单元测试保证。 */

static const uint8_t s_linux_exit0[] = {
    0x31, 0xFF,                   /* xor edi, edi   */
    0xB8, 0x3C, 0x00, 0x00, 0x00, /* mov eax, 0x3c  */
    0x0F, 0x05                    /* syscall        */
};

static const uint8_t s_common_ret0[] = {
    0x31, 0xC0, /* xor eax, eax */
    0xC3        /* ret          */
};

static const uint8_t s_linux_syscall_ret[] = {
    0x0F, 0x05, /* syscall */
    0xC3        /* ret     */
};

static const uint8_t s_common_mfence[] = {
    0x0F, 0xAE, 0xF0 /* mfence */
};

static const uint8_t s_common_nop_pad[] = {
    0x90 /* nop */
};

static const uint8_t s_win32_ret4[] = {
    0xC2, 0x04, 0x00 /* ret 4 (stdcall 清栈) */
};

static const GtStub k_stubs[] = {
    {"linux.exit0", s_linux_exit0, (uint32_t)sizeof(s_linux_exit0), 64, "xor edi,edi; mov eax,60; syscall"},
    {"common.ret0", s_common_ret0, (uint32_t)sizeof(s_common_ret0), 64, "xor eax,eax; ret"},
    {"linux.syscall_ret", s_linux_syscall_ret, (uint32_t)sizeof(s_linux_syscall_ret), 64, "syscall; ret"},
    {"common.mfence", s_common_mfence, (uint32_t)sizeof(s_common_mfence), 64, "mfence"},
    {"common.nop_pad", s_common_nop_pad, (uint32_t)sizeof(s_common_nop_pad), 64, "nop"},
    {"win32.ret4", s_win32_ret4, (uint32_t)sizeof(s_win32_ret4), 32, "ret 4 (stdcall)"},
};

const GtStub *gt_stub_table(uint32_t *count) {
    if (count) *count = (uint32_t)GT_ARRAY_LEN(k_stubs);
    return k_stubs;
}

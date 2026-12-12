#include "gt_codegen.h"

#include "gt_diag.h"
#include "gt_nasm.h"

/* ---------------- 内建最小运行时（NASM 源文本 + 内嵌 NASM 汇编） ----------------
 * 这里不再包含任何自研指令编码：运行时桩写成标准 NASM 源码，按目标格式
 * （win64 / win32 / elf64 / elf32）汇编成目标文件后再并入链接输入。
 *   __gt_write : Windows 走 GetStdHandle/WriteFile；Linux 走 write 系统调用
 *   __gt_exit  : Windows 走 ExitProcess；Linux 走 exit 系统调用
 *   __gt_start / _start : 调用 main 并把返回值作为进程退出码 */

static const char *k_write_win64 =
    "bits 64\n"
    "default rel\n"
    "section .text\n"
    "global __gt_write\n"
    "extern __imp_GetStdHandle\n"
    "extern __imp_WriteFile\n"
    "__gt_write:\n"
    "    sub rsp, 0x48\n"
    "    mov [rsp+0x30], rcx\n"
    "    mov [rsp+0x38], rdx\n"
    "    mov ecx, -11\n"
    "    call [__imp_GetStdHandle]\n"
    "    mov rcx, rax\n"
    "    mov rdx, [rsp+0x30]\n"
    "    mov r8, [rsp+0x38]\n"
    "    lea r9, [rsp+0x28]\n"
    "    mov qword [rsp+0x20], 0\n"
    "    call [__imp_WriteFile]\n"
    "    add rsp, 0x48\n"
    "    ret\n";

static const char *k_write_win32 =
    "bits 32\n"
    "section .text\n"
    "global __gt_write\n"
    "extern __imp_GetStdHandle\n"
    "extern __imp_WriteFile\n"
    "__gt_write:\n"
    "    ; Win32 API 为 stdcall：参数由被调方清理，这里不能再 add esp\n"
    "    push ebx\n"
    "    push esi\n"
    "    push edi\n"
    "    mov esi, [esp+16]\n"
    "    mov edi, [esp+20]\n"
    "    push dword -11\n"
    "    call [__imp_GetStdHandle]\n"
    "    mov ebx, eax\n"
    "    push dword 0\n"
    "    push dword __gt_written\n"
    "    push edi\n"
    "    push esi\n"
    "    push ebx\n"
    "    call [__imp_WriteFile]\n"
    "    pop edi\n"
    "    pop esi\n"
    "    pop ebx\n"
    "    ret\n"
    "section .data\n"
    "__gt_written: dd 0\n";

static const char *k_write_elf64 =
    "bits 64\n"
    "section .text\n"
    "global __gt_write\n"
    "__gt_write:\n"
    "    mov rdx, rsi\n"
    "    mov rsi, rdi\n"
    "    mov edi, 1\n"
    "    mov eax, 1\n"
    "    syscall\n"
    "    ret\n";

static const char *k_write_elf32 =
    "bits 32\n"
    "section .text\n"
    "global __gt_write\n"
    "__gt_write:\n"
    "    push ebx\n"
    "    mov ecx, [esp+8]\n"
    "    mov edx, [esp+12]\n"
    "    mov ebx, 1\n"
    "    mov eax, 4\n"
    "    int 0x80\n"
    "    pop ebx\n"
    "    ret\n";

static const char *k_exit_win64 =
    "bits 64\n"
    "default rel\n"
    "section .text\n"
    "global __gt_exit\n"
    "extern __imp_ExitProcess\n"
    "__gt_exit:\n"
    "    sub rsp, 0x28\n"
    "    call [__imp_ExitProcess]\n"
    "    ud2\n";

static const char *k_exit_win32 =
    "bits 32\n"
    "section .text\n"
    "global __gt_exit\n"
    "extern __imp_ExitProcess\n"
    "__gt_exit:\n"
    "    push dword [esp+4]\n"
    "    call [__imp_ExitProcess]\n"
    "    ud2\n";

static const char *k_exit_elf64 =
    "bits 64\n"
    "section .text\n"
    "global __gt_exit\n"
    "__gt_exit:\n"
    "    mov eax, 60\n"
    "    syscall\n"
    "    ud2\n";

static const char *k_exit_elf32 =
    "bits 32\n"
    "section .text\n"
    "global __gt_exit\n"
    "__gt_exit:\n"
    "    mov eax, 1\n"
    "    mov ebx, [esp+4]\n"
    "    int 0x80\n"
    "    ud2\n";

static const char *k_start_win64 =
    "bits 64\n"
    "default rel\n"
    "section .text\n"
    "global __gt_start\n"
    "extern __imp_ExitProcess\n"
    "extern %s\n"
    "__gt_start:\n"
    "    sub rsp, 0x28\n"
    "    call %s\n"
    "    mov ecx, eax\n"
    "    call [__imp_ExitProcess]\n"
    "    ud2\n";

static const char *k_start_win32 =
    "bits 32\n"
    "section .text\n"
    "global __gt_start\n"
    "extern __imp_ExitProcess\n"
    "extern %s\n"
    "__gt_start:\n"
    "    call %s\n"
    "    push eax\n"
    "    call [__imp_ExitProcess]\n"
    "    ud2\n";

static const char *k_start_elf64 =
    "bits 64\n"
    "section .text\n"
    "global _start\n"
    "extern %s\n"
    "_start:\n"
    "    call %s\n"
    "    mov edi, eax\n"
    "    mov eax, 60\n"
    "    syscall\n"
    "    ud2\n";

static const char *k_start_elf32 =
    "bits 32\n"
    "section .text\n"
    "global _start\n"
    "extern %s\n"
    "_start:\n"
    "    call %s\n"
    "    mov ebx, eax\n"
    "    mov eax, 1\n"
    "    int 0x80\n"
    "    ud2\n";

static const char *nasm_fmt(const GtAbi *abi) {
    switch (abi->kind) {
    case GT_ABI_WIN64: return "win64";
    case GT_ABI_WIN32: return "win32";
    case GT_ABI_SYSV64: return "elf64";
    default: return "elf32";
    }
}

/* 汇编源码 → 目标文件 → 并入 obj；dll 非空时把未定义的 __imp_* 标记为导入 */
/* 目标文件里的 __imp_* 只是未定义符号（NASM 甚至只出现在重定位表里），
 * 需要补上所属 DLL 才能生成 PE 导入表。 */
static void mark_import(GtObject *obj, const char *name, const char *dll) {
    uint32_t i;
    for (i = 0; i < obj->nsyms; i++) {
        if (strcmp(obj->syms[i].name, name) == 0) {
            obj->syms[i].kind = GT_SYM_IMPORT;
            obj->syms[i].section = 0;
            obj->syms[i].offset = 0;
            snprintf(obj->syms[i].dll, sizeof(obj->syms[i].dll), "%s", dll);
            return;
        }
    }
    gt_obj_add_symbol(obj, name, GT_SYM_IMPORT, 0, 0, dll);
}

static bool merge_nasm(GtObject *obj, const char *src, const GtAbi *abi, const char *dll) {
    char err[1024];
    char *path;
    GtObject *o;
    uint32_t i;

    err[0] = '\0';
    path = gt_nasm_assemble_to_file(src, nasm_fmt(abi), err, sizeof(err));
    if (!path) {
        gt_diag(GT_DIAG_ERROR, "运行时桩汇编失败（%s）: %s", nasm_fmt(abi), err[0] ? err : "未知错误");
        return false;
    }
    o = gt_obj_read(path, err, sizeof(err));
    remove(path);
    free(path);
    if (!o) {
        gt_diag(GT_DIAG_ERROR, "运行时桩目标文件解析失败: %s", err[0] ? err : "未知错误");
        return false;
    }
    if (gt_obj_merge(obj, o, err, sizeof(err)) != 0) {
        gt_diag(GT_DIAG_ERROR, "运行时桩并入目标失败: %s", err[0] ? err : "未知错误");
        gt_obj_free(o);
        return false;
    }
    gt_obj_free(o);
    if (!dll) return true;
    for (i = 0; i < obj->nrelocs; i++) {
        const char *nm = obj->relocs[i].sym;
        if (strncmp(nm, "__imp_", 6) == 0) mark_import(obj, nm, dll);
    }
    for (i = 0; i < obj->nsyms; i++) {
        const char *nm;
        if (obj->syms[i].kind != GT_SYM_GLOBAL || strncmp(obj->syms[i].name, "__imp_", 6) != 0) continue;
        nm = obj->syms[i].name;
        mark_import(obj, nm, dll);
    }
    return true;
}

static const char *win_dll(const GtAbi *abi) {
    return (abi->kind == GT_ABI_WIN64 || abi->kind == GT_ABI_WIN32) ? "kernel32.dll" : NULL;
}

/* ---------------- 裸机目标（x86_64-none / i686-none） ----------------
 * 32 位镜像带 Multiboot v1 头，可由 GRUB / QEMU `-kernel` 直接加载并启动；
 * 64 位镜像为纯静态 ELF64（假设 loader 已进入 long mode 后跳转 _start）。
 * 输出走 COM1 串口（115200 8N1），因此 put/print 在裸机上直接可用。 */

static const char *k_bare32 =
    "bits 32\n"
    "section .text\n"
    "align 4\n"
    "mb_header:\n"
    "    dd 0x1BADB002\n"
    "    dd 0x00000003\n"
    "    dd -(0x1BADB002 + 0x00000003)\n"
    "extern main\n"
    "global _start\n"
    "_start:\n"
    "    mov esp, stack_top\n"
    "    call main\n"
    "    cli\n"
    ".hang:\n"
    "    hlt\n"
    "    jmp .hang\n"
    "\n"
    "global __gt_write\n"
    "__gt_write:\n"
    "    push ebx\n"
    "    push esi\n"
    "    push edi\n"
    "    mov esi, [esp+16]\n"
    "    mov edi, [esp+20]\n"
    "    cmp byte [serial_ready], 0\n"
    "    jne .loop\n"
    "    mov byte [serial_ready], 1\n"
    "    mov dx, 0x3F9\n"
    "    xor al, al\n"
    "    out dx, al\n"
    "    mov dx, 0x3FB\n"
    "    mov al, 0x80\n"
    "    out dx, al\n"
    "    mov dx, 0x3F8\n"
    "    mov al, 1\n"
    "    out dx, al\n"
    "    mov dx, 0x3F9\n"
    "    xor al, al\n"
    "    out dx, al\n"
    "    mov dx, 0x3FB\n"
    "    mov al, 3\n"
    "    out dx, al\n"
    "    mov dx, 0x3FA\n"
    "    mov al, 0xC7\n"
    "    out dx, al\n"
    "    mov dx, 0x3F9\n"
    "    xor al, al\n"
    "    out dx, al\n"
    ".loop:\n"
    "    test edi, edi\n"
    "    jz .done\n"
    ".wait:\n"
    "    mov dx, 0x3FD\n"
    "    in al, dx\n"
    "    test al, 0x20\n"
    "    jz .wait\n"
    "    mov dx, 0x3F8\n"
    "    mov al, [esi]\n"
    "    out dx, al\n"
    "    inc esi\n"
    "    dec edi\n"
    "    jmp .loop\n"
    ".done:\n"
    "    pop edi\n"
    "    pop esi\n"
    "    pop ebx\n"
    "    ret\n"
    "\n"
    "global __gt_exit\n"
    "__gt_exit:\n"
    "    cli\n"
    ".halt:\n"
    "    hlt\n"
    "    jmp .halt\n"
    "\n"
    "global __gt_outb\n"
    "__gt_outb:\n"
    "    mov edx, [esp+4]\n"
    "    mov al, [esp+8]\n"
    "    out dx, al\n"
    "    ret\n"
    "\n"
    "global __gt_inb\n"
    "__gt_inb:\n"
    "    mov edx, [esp+4]\n"
    "    xor eax, eax\n"
    "    in al, dx\n"
    "    ret\n"
    "\n"
    "global __gt_cli\n"
    "__gt_cli:\n"
    "    cli\n"
    "    ret\n"
    "\n"
    "global __gt_sti\n"
    "__gt_sti:\n"
    "    sti\n"
    "    ret\n"
    "\n"
    "global __gt_hlt\n"
    "__gt_hlt:\n"
    "    hlt\n"
    "    ret\n"
    "\n"
    "section .data\n"
    "serial_ready: db 0\n"
    "align 16\n"
    "stack_bottom: times 16384 db 0\n"
    "stack_top:\n";

static const char *k_bare64 =
    "bits 64\n"
    "default abs\n"
    "section .text\n"
    "extern main\n"
    "global _start\n"
    "_start:\n"
    "    mov rsp, stack_top\n"
    "    call main\n"
    "    cli\n"
    ".hang:\n"
    "    hlt\n"
    "    jmp .hang\n"
    "\n"
    "global __gt_write\n"
    "__gt_write:\n"
    "    push rbx\n"
    "    push r12\n"
    "    mov rbx, rdi\n"
    "    mov r12, rsi\n"
    "    cmp byte [serial_ready], 0\n"
    "    jne .loop\n"
    "    mov byte [serial_ready], 1\n"
    "    mov dx, 0x3F9\n"
    "    xor al, al\n"
    "    out dx, al\n"
    "    mov dx, 0x3FB\n"
    "    mov al, 0x80\n"
    "    out dx, al\n"
    "    mov dx, 0x3F8\n"
    "    mov al, 1\n"
    "    out dx, al\n"
    "    mov dx, 0x3F9\n"
    "    xor al, al\n"
    "    out dx, al\n"
    "    mov dx, 0x3FB\n"
    "    mov al, 3\n"
    "    out dx, al\n"
    "    mov dx, 0x3FA\n"
    "    mov al, 0xC7\n"
    "    out dx, al\n"
    "    mov dx, 0x3F9\n"
    "    xor al, al\n"
    "    out dx, al\n"
    ".loop:\n"
    "    test r12, r12\n"
    "    jz .done\n"
    ".wait:\n"
    "    mov dx, 0x3FD\n"
    "    in al, dx\n"
    "    test al, 0x20\n"
    "    jz .wait\n"
    "    mov dx, 0x3F8\n"
    "    mov al, [rbx]\n"
    "    out dx, al\n"
    "    inc rbx\n"
    "    dec r12\n"
    "    jmp .loop\n"
    ".done:\n"
    "    pop r12\n"
    "    pop rbx\n"
    "    ret\n"
    "\n"
    "global __gt_exit\n"
    "__gt_exit:\n"
    "    cli\n"
    ".halt:\n"
    "    hlt\n"
    "    jmp .halt\n"
    "\n"
    "global __gt_outb\n"
    "__gt_outb:\n"
    "    mov rdx, rdi\n"
    "    mov rax, rsi\n"
    "    out dx, al\n"
    "    ret\n"
    "\n"
    "global __gt_inb\n"
    "__gt_inb:\n"
    "    mov rdx, rdi\n"
    "    xor eax, eax\n"
    "    in al, dx\n"
    "    ret\n"
    "\n"
    "global __gt_cli\n"
    "__gt_cli:\n"
    "    cli\n"
    "    ret\n"
    "\n"
    "global __gt_sti\n"
    "__gt_sti:\n"
    "    sti\n"
    "    ret\n"
    "\n"
    "global __gt_hlt\n"
    "__gt_hlt:\n"
    "    hlt\n"
    "    ret\n"
    "\n"
    "section .data\n"
    "serial_ready: db 0\n"
    "align 16\n"
    "stack_bottom: times 16384 db 0\n"
    "stack_top:\n";

/* 裸机运行时：_start + 串口 write/exit + 端口 IO/CPU 控制内建 */
void gt_rt_add_bare(GtObject *obj, int bits) {
    if (!obj) return;
    merge_nasm(obj, bits == 32 ? k_bare32 : k_bare64, bits == 32 ? gt_abi_sysv32() : gt_abi_sysv64(),
               NULL);
}


void gt_rt_add_write(GtObject *obj, const GtAbi *abi) {
    const char *src;
    if (!obj || !abi) return;
    switch (abi->kind) {
    case GT_ABI_WIN64: src = k_write_win64; break;
    case GT_ABI_WIN32: src = k_write_win32; break;
    case GT_ABI_SYSV64: src = k_write_elf64; break;
    default: src = k_write_elf32; break;
    }
    merge_nasm(obj, src, abi, win_dll(abi));
}

void gt_rt_add_exit(GtObject *obj, const GtAbi *abi) {
    const char *src;
    if (!obj || !abi) return;
    switch (abi->kind) {
    case GT_ABI_WIN64: src = k_exit_win64; break;
    case GT_ABI_WIN32: src = k_exit_win32; break;
    case GT_ABI_SYSV64: src = k_exit_elf64; break;
    default: src = k_exit_elf32; break;
    }
    merge_nasm(obj, src, abi, win_dll(abi));
}

void gt_rt_add_start(GtObject *obj, const GtAbi *abi, const char *entry) {
    char src[1024];
    const char *fmt;
    if (!obj || !abi || !entry || !*entry) return;
    switch (abi->kind) {
    case GT_ABI_WIN64: fmt = k_start_win64; break;
    case GT_ABI_WIN32: fmt = k_start_win32; break;
    case GT_ABI_SYSV64: fmt = k_start_elf64; break;
    default: fmt = k_start_elf32; break;
    }
    snprintf(src, sizeof(src), fmt, entry, entry);
    merge_nasm(obj, src, abi, win_dll(abi));
}

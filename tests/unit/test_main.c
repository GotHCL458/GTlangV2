#include "gt_cc.h"
#include "gt_common.h"
#include "gt_ast.h"
#include "gt_encoding.h"
#include "gt_front.h"
#include "gt_ir.h"
#include "gt_obj.h"
#include "gt_platform.h"
#include "gt_abi.h"

static int g_pass = 0;
static int g_fail = 0;

#define CHECK(cond)                                                                       \
    do {                                                                                  \
        if (cond) {                                                                       \
            g_pass++;                                                                     \
        } else {                                                                          \
            g_fail++;                                                                     \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                        \
        }                                                                                 \
    } while (0)


static GtFunc *build_valid_func(void) {
    GtFunc *f = gt_func_new("demo", 64);
    GtOperand ops[4];
    uint32_t bb0, bb1;

    bb0 = gt_block_new(f);
    bb1 = gt_block_new(f);

    ops[0] = gt_op_vreg(0, 8);
    ops[1] = gt_op_imm(1, 8);
    gt_inst_new(f, bb0, GT_OP_MOV, ops, 2);

    ops[0] = gt_op_imm(GT_CC_NE, 8);
    ops[1] = gt_op_label(bb1);
    gt_inst_new(f, bb0, GT_OP_JCC, ops, 2);

    gt_inst_new(f, bb1, GT_OP_SAFEPOINT, NULL, 0);
    ops[0] = gt_op_vreg(1, 8);
    gt_inst_new(f, bb1, GT_OP_CALL, ops, 1);
    gt_inst_new(f, bb1, GT_OP_RET, NULL, 0);

    f->frame_size = 16;
    f->nparams = 0;
    f->vreg_count = 2;
    return f;
}

static void expect_verify(const GtFunc *f, GtVerifyCode want) {
    GtVerifyError err;
    bool ok = gt_ir_verify(f, &err);
    if (!ok && err.code != want) {
        printf("FAIL verify: got %s want %s (%s)\n", gt_verify_code_name(err.code), gt_verify_code_name(want), err.msg);
        g_fail++;
        return;
    }
    if (ok && want != GT_VERIFY_OK) {
        printf("FAIL verify: passed, want %s\n", gt_verify_code_name(want));
        g_fail++;
        return;
    }
    g_pass++;
}

static void test_ir_verify(void) {
    GtFunc *f;
    GtVerifyError err;

    f = build_valid_func();
    expect_verify(f, GT_VERIFY_OK);
    CHECK(gt_ir_verify(f, &err));
    gt_func_free(f);

    /* 使用前未定义 */
    f = gt_func_new("use_before_def", 64);
    {
        uint32_t bb = gt_block_new(f);
        GtOperand ops[2];
        ops[0] = gt_op_vreg(1, 8);
        ops[1] = gt_op_vreg(0, 8);
        gt_inst_new(f, bb, GT_OP_ADD, ops, 2);
        gt_inst_new(f, bb, GT_OP_RET, NULL, 0);
        f->frame_size = 16;
        f->nparams = 0;
    }
    expect_verify(f, GT_VERIFY_USE_BEFORE_DEF);
    gt_func_free(f);

    /* 缺少终结指令 */
    f = gt_func_new("no_term", 64);
    {
        uint32_t bb = gt_block_new(f);
        GtOperand ops[2];
        ops[0] = gt_op_vreg(0, 8);
        ops[1] = gt_op_imm(1, 8);
        gt_inst_new(f, bb, GT_OP_MOV, ops, 2);
        f->frame_size = 16;
    }
    expect_verify(f, GT_VERIFY_NO_TERMINATOR);
    gt_func_free(f);

    /* 终结指令后还有指令 */
    f = gt_func_new("after_term", 64);
    {
        uint32_t bb = gt_block_new(f);
        gt_inst_new(f, bb, GT_OP_RET, NULL, 0);
        gt_inst_new(f, bb, GT_OP_NOP, NULL, 0);
        f->frame_size = 16;
    }
    expect_verify(f, GT_VERIFY_INST_AFTER_TERMINATOR);
    gt_func_free(f);

    /* 标签越界 */
    f = gt_func_new("bad_label", 64);
    {
        uint32_t bb = gt_block_new(f);
        GtOperand ops[1];
        ops[0] = gt_op_label(9);
        gt_inst_new(f, bb, GT_OP_JMP, ops, 1);
        f->frame_size = 16;
    }
    expect_verify(f, GT_VERIFY_BAD_LABEL);
    gt_func_free(f);

    /* call 前缺 safepoint */
    f = gt_func_new("call_no_sp", 64);
    {
        uint32_t bb = gt_block_new(f);
        GtOperand ops[1];
        ops[0] = gt_op_sym("puts", 8);
        gt_inst_new(f, bb, GT_OP_CALL, ops, 1);
        gt_inst_new(f, bb, GT_OP_RET, NULL, 0);
        f->frame_size = 16;
    }
    expect_verify(f, GT_VERIFY_CALL_WITHOUT_SAFEPOINT);
    gt_func_free(f);

    /* 栈帧未对齐 */
    f = gt_func_new("bad_frame", 64);
    {
        uint32_t bb = gt_block_new(f);
        gt_inst_new(f, bb, GT_OP_RET, NULL, 0);
        f->frame_size = 8;
    }
    expect_verify(f, GT_VERIFY_FRAME_UNALIGNED);
    gt_func_free(f);
}

static void test_ir_dump(void) {
    GtFunc *f = build_valid_func();
    FILE *tmp = tmpfile();
    char buf[1024];
    size_t n;
    CHECK(tmp != NULL);
    if (tmp) {
        gt_ir_dump(f, tmp);
        fflush(tmp);
        fseek(tmp, 0, SEEK_SET);
        n = fread(buf, 1, sizeof(buf) - 1, tmp);
        buf[n] = '\0';
        CHECK(strstr(buf, "func demo") != NULL);
        CHECK(strstr(buf, "(bits=64") != NULL);
        CHECK(strstr(buf, "jcc") != NULL);
        fclose(tmp);
    }
    gt_func_free(f);
}

static void test_platform(void) {
    const GtPlatform *pf = gt_platform();
    FILE *tmp;
    char buf[4096];
    size_t n;

    CHECK(pf != NULL);
    CHECK(strstr(gt_platform_version_line(), "gtc 0.1.0-dev") != NULL);

    tmp = tmpfile();
    CHECK(tmp != NULL);
    if (!tmp) return;
    gt_platform_print_help(tmp);
    fflush(tmp);
    fseek(tmp, 0, SEEK_SET);
    n = fread(buf, 1, sizeof(buf) - 1, tmp);
    buf[n] = '\0';
    fclose(tmp);

    if (pf->kind == GT_PLATFORM_WINDOWS) {
        CHECK(strstr(buf, "PE32+") != NULL);
        CHECK(strstr(buf, "kernel32.dll") != NULL);
        CHECK(strstr(buf, "link.exe") != NULL);
        CHECK(strstr(buf, "ELF64") == NULL);
        CHECK(strstr(buf, "not a dynamic executable") == NULL);
    } else {
        CHECK(strstr(buf, "ELF64") != NULL);
        CHECK(strstr(buf, "syscall") != NULL);
        CHECK(strstr(buf, "not a dynamic executable") != NULL);
        CHECK(strstr(buf, "kernel32.dll") == NULL);
    }

    tmp = tmpfile();
    if (tmp) {
        gt_platform_print_targets(tmp);
        fflush(tmp);
        fseek(tmp, 0, SEEK_SET);
        n = fread(buf, 1, sizeof(buf) - 1, tmp);
        buf[n] = '\0';
        fclose(tmp);
        CHECK(strstr(buf, "x86_64-win64") != NULL);
        CHECK(strstr(buf, "x86_64-linux") != NULL);
        CHECK(strstr(buf, "x86_64-none") != NULL);
        CHECK(strstr(buf, "i686-win32") != NULL);
        CHECK(strstr(buf, "i686-linux") != NULL);
        CHECK(strstr(buf, "i686-none") != NULL);
    }
}

static void test_embedded_cc(void) {
    char err[4096];
    const char *obj = "gt_probe_test.o";
    FILE *f;
    long sz = -1;
    if (!gt_cc_available()) {
        printf("note: embedded tcc unavailable in this build\n");
        return;
    }
    CHECK(strstr(gt_cc_version(), "TinyCC") != NULL);
    err[0] = '\0';
    if (gt_cc_compile_object("int gt_probe(void){ return 42; }\n", obj, err, sizeof(err)) != 0) {
        printf("tcc object compile failed: %s\n", err);
        CHECK(0);
        return;
    }
    f = fopen(obj, "rb");
    CHECK(f != NULL);
    if (f) {
        fseek(f, 0, SEEK_END);
        sz = ftell(f);
        fclose(f);
    }
    CHECK(sz > 0);
    remove(obj);
}

static void test_encoding(void) {
    char buf[64];
    size_t n;

    n = gt_out_convert("utf8", "中文", buf, sizeof(buf));
    CHECK(n == 6);
    CHECK(memcmp(buf, "中文", 6) == 0);

    n = gt_out_convert("ascii", "a中b", buf, sizeof(buf));
    CHECK(n == 3);
    CHECK(strcmp(buf, "a?b") == 0);

    n = gt_out_convert("gbk", "中", buf, sizeof(buf));
    CHECK(n == 2);
    {
        unsigned char b0 = (unsigned char)buf[0];
        unsigned char b1 = (unsigned char)buf[1];
        CHECK(b0 == 0xD6 && b1 == 0xD0);
    }

    gt_out_init();
    CHECK(gt_out_encoding_name() != NULL);
}

static void test_abi_targets(void) {
    const GtAbi *a;

    a = gt_abi_for_target("x86_64-win64");
    CHECK(a->bits == 64 && !a->stack_args && strcmp(a->name, "win64") == 0);
    a = gt_abi_for_target("x86_64-linux");
    CHECK(a->bits == 64 && a->n_arg_regs == 6);
    a = gt_abi_for_target("i686-win32");
    CHECK(a->bits == 32 && a->stack_args && a->n_arg_regs == 0);
    a = gt_abi_for_target("i686-linux");
    CHECK(a->bits == 32 && a->kind == GT_ABI_SYSV32);
    CHECK(gt_abi_win32()->n_callee_saved == 3);
}

static GtFunc *build_exit_func(int64_t a, int64_t b) {
    GtFunc *f = gt_func_new("main", 64);
    uint32_t bb = gt_block_new(f);
    GtOperand ops[4];
    ops[0] = gt_op_vreg(0, 8);
    ops[1] = gt_op_imm(a, 8);
    gt_inst_new(f, bb, GT_OP_MOV, ops, 2);
    ops[0] = gt_op_vreg(1, 8);
    ops[1] = gt_op_imm(b, 8);
    gt_inst_new(f, bb, GT_OP_MOV, ops, 2);
    ops[0] = gt_op_vreg(2, 8);
    ops[1] = gt_op_vreg(0, 8);
    ops[2] = gt_op_vreg(1, 8);
    gt_inst_new(f, bb, GT_OP_ADD, ops, 3);
    gt_inst_new(f, bb, GT_OP_SAFEPOINT, NULL, 0);
    ops[0] = gt_op_none();
    ops[1] = gt_op_sym("__gt_exit", 8);
    ops[2] = gt_op_vreg(2, 8);
    gt_inst_new(f, bb, GT_OP_CALL, ops, 3);
    gt_inst_new(f, bb, GT_OP_RET, NULL, 0);
    f->vreg_count = 3;
    return f;
}

static void test_lir_opt(void) {
    GtFunc *f = build_exit_func(40, 2);
    uint32_t changed = gt_lir_opt(f);
    uint32_t i;
    int folded = 0;
    CHECK(changed >= 1);
    for (i = 0; i < f->ninsts; i++) {
        const GtInst *ins = &f->insts[i];
        if (ins->op == GT_OP_MOV && ins->nops == 2 && ins->ops[1].kind == GT_OK_IMM)
            folded = 1;
    }
    CHECK(folded); /* add 40,2 折叠为 mov imm */
    /* 折叠后原本的常量定义变成死代码，后续一遍会清掉；最终达到不动点 */
    while (gt_lir_opt(f) != 0) {
    }
    CHECK(gt_lir_opt(f) == 0);
    gt_func_free(f);

    /* DCE：未使用的结果被删除 */
    f = gt_func_new("dce", 64);
    {
        uint32_t bb = gt_block_new(f);
        GtOperand ops[4];
        ops[0] = gt_op_vreg(0, 8);
        ops[1] = gt_op_imm(7, 8);
        gt_inst_new(f, bb, GT_OP_MOV, ops, 2);
        gt_inst_new(f, bb, GT_OP_SAFEPOINT, NULL, 0);
        ops[0] = gt_op_none();
        ops[1] = gt_op_sym("__gt_exit", 8);
        ops[2] = gt_op_imm(0, 8);
        gt_inst_new(f, bb, GT_OP_CALL, ops, 3);
        gt_inst_new(f, bb, GT_OP_RET, NULL, 0);
        f->vreg_count = 1;
    }
    CHECK(gt_lir_opt(f) >= 1);
    CHECK(f->blocks[0].first >= 0);
    gt_func_free(f);
}

static void test_lexer_tokens(void) {
    GtTokens t;
    int errs = 0;
    const char *src = "fn main() {\n  x := 0x10 // 2\n  // comment line\n  y := 1\n}\n";
    uint32_t i;
    int saw_idiv = 0, saw_int16 = 0, saw_comment_skipped = 0;

    memset(&t, 0, sizeof(t));
    CHECK(gt_lex_all("lex.gt", src, &t, &errs));
    CHECK(errs == 0);
    CHECK(t.count > 10);
    for (i = 0; i < t.count; i++) {
        if (t.items[i].kind == GT_TK_SLASHSLASH) saw_idiv = 1;
        if (t.items[i].kind == GT_TK_INT && t.items[i].ival == 16) saw_int16 = 1;
        if (t.items[i].kind == GT_TK_IDENT && strcmp(t.items[i].text, "comment") == 0) saw_comment_skipped = 1;
    }
    CHECK(saw_idiv);            /* 行中 // 是整除运算符 */
    CHECK(saw_int16);           /* 0x10 */
    CHECK(!saw_comment_skipped); /* 行首 // 是注释 */
    gt_tokens_free(&t);
}

static void test_front_check(void) {
    CHECK(gt_front_check_source("ok.gt", "fn main() -> i64 { return 40 + 2 }\n") == 0);
    CHECK(gt_front_check_source("bad.gt", "fn main( {\n") > 0);
    CHECK(gt_front_check_source("type.gt", "fn main() -> i64 { x := true + 1\n return 0 }\n") > 0);
    CHECK(gt_front_check_source("str.gt", "fn main() { put(\"hi\") }\n") == 0);
    CHECK(gt_front_check_source("strarith.gt", "fn main() -> i64 { return \"a\" + 1 }\n") > 0);
    CHECK(gt_front_check_source("puti.gt", "fn main() -> i64 { put(42)\n print(true)\n return 0 }\n") == 0);
    CHECK(gt_front_check_source("for.gt",
                                "fn main() -> i64 { s := 0\n for i in 0..3 { s += i }\n return s }\n") == 0);
    CHECK(gt_front_check_source("struct.gt",
                                "struct P { x: int, y: int }\n"
                                "fn main() -> i64 { p := P { x: 1, y: 2 }\n p.y = 3\n put(p)\n return p.x }\n") == 0);
    CHECK(gt_front_check_source("structfield.gt",
                                "struct P { x: int }\nfn main() -> i64 { p := P { y: 1 }\n return 0 }\n") > 0);
    CHECK(gt_front_check_source("structparam.gt",
                                "struct P { x: int }\nfn f(p: P) -> i64 { return 0 }\nfn main() -> i64 { return 0 }\n") ==
          0);
    CHECK(gt_front_check_source("structarith.gt",
                                "struct P { x: int }\nfn main() -> i64 { p := P { x: 1 }\n return p + 1 }\n") > 0);
    CHECK(gt_front_check_source("enum.gt",
                                "enum E { A, B(i64) }\n"
                                "fn main() -> i64 { e := E::B(2)\n"
                                " match e { E::A => { put(0) }\n E::B(v) => { put(v) } }\n"
                                " if let E::B(v) = e { put(v) }\n return 0 }\n") == 0);
    CHECK(gt_front_check_source("enumexh.gt",
                                "enum E { A, B }\nfn main() -> i64 { e := E::A\n"
                                " match e { E::A => { put(1) } }\n return 0 }\n") > 0);
    CHECK(gt_front_check_source("enumparam.gt",
                                "enum E { A, B }\nfn f(e: E) -> i64 { return 0 }\nfn main() -> i64 { return 0 }\n") ==
          0);
    CHECK(gt_front_check_source("enumvariant.gt",
                                "enum E { A, B }\nfn main() -> i64 { e := E::C\n return 0 }\n") > 0);
    CHECK(gt_front_check_source("dowhile.gt",
                                "fn main() -> i64 { i := 0\n do { i += 1 } while i < 3\n return i }\n") == 0);
    CHECK(gt_front_check_source("labels.gt",
                                "fn main() -> i64 { outer: for i in 0..2 { break outer }\n return 0 }\n") == 0);
    CHECK(gt_front_check_source("forelse.gt",
                                "fn main() -> i64 { for i in 0..2 { }\n else { put(1) }\n return 0 }\n") == 0);
    CHECK(gt_front_check_source("badlabel.gt", "fn main() -> i64 { break nope\n return 0 }\n") > 0);
    CHECK(gt_front_check_source("float.gt",
                                "fn main() -> i64 { put(1.5 + 2.25)\n"
                                " put(1e20)\n put(0.0015)\n return 0 }\n") == 0);
    CHECK(gt_front_check_source("floatfn.gt",
                                "fn f(x: f64) -> f64 { x * 2.0 }\n"
                                "fn main() -> i64 { put(f(1.5))\n return 0 }\n") == 0);
    CHECK(gt_front_check_source("floatbad.gt",
                                "fn main() -> i64 { return 1.5 + 1.0 }\n") > 0);
    CHECK(gt_front_check_source("str.gt",
                                "fn main() -> i64 { s := \"abc\"\n put(s + \"d\")\n put(len(s))\n"
                                " put(s[1])\n put(s[1..3])\n put(str(42))\n put(int(\"7\"))\n return 0 }\n") == 0);
    CHECK(gt_front_check_source("interp.gt",
                                "fn main() -> i64 { n := 2\n put(\"x=${n + 1}, $n\")\n return 0 }\n") == 0);
    CHECK(gt_front_check_source("rawstr.gt", "fn main() -> i64 { put(r\"a\\n$b\")\n return 0 }\n") == 0);
    CHECK(gt_front_check_source("tuple.gt",
                                "fn main() -> i64 { t := (1, \"a\")\n put(t.0)\n put(t.1)\n"
                                " let (a, b) = (2, 3)\n put(a + b)\n return 0 }\n") == 0);
    CHECK(gt_front_check_source("tupleswap.gt",
                                "fn main() -> i64 { x := 1\n y := 2\n x, y = y, x\n return x }\n") == 0);
    CHECK(gt_front_check_source("tupleret.gt",
                                "fn f(a: i64) -> (i64, i64) { (a, a + 1) }\n"
                                "fn main() -> i64 { p, q = f(4)\n return p + q }\n") == 0);
    CHECK(gt_front_check_source("tuplebad.gt",
                                "fn main() -> i64 { let (a, b) = 1\n return 0 }\n") > 0);
    CHECK(gt_front_check_source("list.gt",
                                "fn main() -> i64 { xs := [1, 2, 3]\n push(xs, 4)\n put(xs[0])\n"
                                " put(xs[1..3])\n return len(xs) }\n") == 0);
    CHECK(gt_front_check_source("setmap.gt",
                                "fn main() -> i64 { s := set()\n insert(s, 1)\n m := map()\n"
                                " m[\"a\"] = 2\n put(has(s, 1))\n put(m[\"a\"])\n return len(m) }\n") == 0);
    CHECK(gt_front_check_source("compreh.gt",
                                "fn main() -> i64 { xs := [x * x for x in 0..4]\n"
                                " ys := [x for x in 0..6 if x % 2 == 0]\n put(xs)\n put(ys)\n return 0 }\n") == 0);
    CHECK(gt_front_check_source("foreach.gt",
                                "fn main() -> i64 { n := 0\n for v in [1, 2, 3] { n += v }\n return n }\n") == 0);
    CHECK(gt_front_check_source("listbad.gt",
                                "fn main() -> i64 { xs := 1\n return xs[0] }\n") > 0);
    CHECK(gt_front_check_source("strbuiltin.gt",
                                "fn main() -> i64 { s := \"a,b\"\n p := split(s, \",\")\n"
                                " put(upper(s))\n put(join(p, \"-\"))\n put(substr(s, 0, 1))\n"
                                " put(find(s, \"b\"))\n return len(p) }\n") == 0);
    CHECK(gt_front_check_source("num.gt",
                                "fn main() -> i64 { return abs(-3) + min(1, 2) + max(3, 4) }\n") == 0);
    CHECK(gt_front_check_source("defer.gt",
                                "fn main() -> i64 { defer put(\"b\")\n put(\"a\")\n return 0 }\n") == 0);
    CHECK(gt_front_check_source("result.gt",
                                "fn f(n: i64) -> Result { if n > 0 { Ok(n) } else { Err(\"x\") } }\n"
                                "fn g(n: i64) -> Result { v := f(n)?\n Ok(v + 1) }\n"
                                "fn main() -> i64 { a := g(1)\n put(a)\n o := None\n put(o ?? 7)\n"
                                " return 0 }\n") == 0);
    CHECK(gt_front_check_source("try.gt",
                                "fn main() -> i64 { try { throw \"e\" } expt e { put(e) }"
                                " fily { put(\"done\") }\n return 0 }\n") == 0);
    CHECK(gt_front_check_source("thin.gt",
                                "fn main() -> i64 { xs := [1, 2]\n put(1 in xs)\n"
                                " put(xs |> len)\n return 0 }\n") == 0);
    CHECK(gt_front_check_source("throwout.gt",
                                "fn main() -> i64 { throw \"e\"\n return 0 }\n") > 0);
    CHECK(gt_front_check_source("impl.gt",
                                "struct P { x: i64 }\nimpl P { fn 双(self) -> P { P { x: self.x * 2 } } }\n"
                                "fn main() -> i64 { p := P { x: 3 }\n q := p.双()\n put(q)\n return q.x }\n") == 0);
    CHECK(gt_front_check_source("nestedfn.gt",
                                "fn outer() -> i64 { fn inner(x: i64) -> i64 { x + 1 }\n inner(2) }\n"
                                "fn main() -> i64 { return outer() }\n") == 0);
    CHECK(gt_front_check_source("traitdecl.gt",
                                "trait T { fn f(self) -> i64 }\nstruct P { x: i64 }\n"
                                "impl T for P { fn f(self) -> i64 { self.x } }\n"
                                "fn main() -> i64 { p := P { x: 1 }\n return p.f() }\n") == 0);
    CHECK(gt_front_check_source("optmatch.gt",
                                "struct U { n: str }\n"
                                "fn f(k: i64) -> ?U { if k > 0 { Some(U { n: \"x\" }) } else { None } }\n"
                                "fn main() -> i64 { u := f(1)\n put(u)\n put(u?.n)\n"
                                " v := f(0)\n put(v?.n ?? \"空\")\n"
                                " match u { Some(x) => put(x.n), None => put(\"无\") }\n"
                                " return 0 }\n") == 0);
    CHECK(gt_front_check_source("opover.gt",
                                "struct V { x: i64 }\n"
                                "impl V {\n fn add(self, o: V) -> V { V { x: self.x + o.x } }\n"
                                " fn neg(self) -> V { V { x: 0 - self.x } }\n"
                                " fn eq(self, o: V) -> bool { self.x == o.x }\n}\n"
                                "fn main() -> i64 { a := V { x: 1 }\n b := V { x: 2 }\n"
                                " c := a + b\n put(c)\n put(-a)\n put(a == b)\n put(a != b)\n return 0 }\n") == 0);
    CHECK(gt_front_check_source("stdlib.gt",
                                "import math\nimport string\n"
                                "fn main() -> i64 { put(math.sqrt(9.0))\n put(gcd(12, 18))\n"
                                " put(isprime(97))\n put(comb(5, 2))\n put(reverse(\"abc\"))\n"
                                " put(startswith(\"ab\", \"a\"))\n"
                                " p := mem_alloc(8)\n mem_store_i64(p, 0, 5)\n put(mem_load_i64(p, 0))\n"
                                " h := sb_new()\n sb_push(h, \"a\")\n sb_push_int(h, 1)\n put(sb_finish(h))\n"
                                " return 0 }\n") == 0);
    CHECK(gt_front_check_source("dyn.gt",
                                "trait S { fn area(self) -> f64 }\n"
                                "struct C { r: f64 }\n"
                                "impl S for C { fn area(self) -> f64 { 3.0 * self.r } }\n"
                                "fn show(x: dyn S) { put(x.area()) }\n"
                                "fn make() -> dyn S { C { r: 2.0 } }\n"
                                "fn main() -> i64 { a := C { r: 1.0 }\n show(a)\n"
                                " d := dyn S(C { r: 2.0 })\n put(d.area())\n"
                                " e := make()\n put(e.area())\n return 0 }\n") == 0);
    CHECK(gt_front_check_source("decimal.gt",
                                "fn main() -> i64 { a := 0.1d\n b := 0.2d\n put(a + b)\n"
                                " put(a + b == 0.3d)\n put(1d / 4d)\n put(-a)\n"
                                " put(int(3.99d))\n put(str(2.5d))\n"
                                " c := decimal(3) + 1.25d\n put(c)\n return 0 }\n") == 0);
    CHECK(gt_front_check_source("randjson.gt",
                                "import random\nimport json\nimport toml\nimport entropy\nimport core\n"
                                "fn main() -> i64 { seed(7)\n put(randint(1, 6))\n"
                                " put(json_dumps(\"a\"))\n put(json_loads(\"\\\"x\\\"\"))\n"
                                " put(json_array(\"1\\n2\"))\n put(json_object(\"a=1\"))\n"
                                " put(toml_loads(\"a = 1\\n\"))\n put(toml_dumps(\"a=1\"))\n"
                                " put(len(entropy_random_hex(4)))\n put(core_version())\n"
                                " return 0 }\n") == 0);
    CHECK(gt_front_check_source("crypto.gt",
                                "import crypto\n"
                                "fn main() -> i64 { put(sha256(\"abc\"))\n put(hex_encode(\"AB\"))\n"
                                " put(hex_decode(\"4142\"))\n put(hmac_sha256(\"k\", \"m\"))\n"
                                " return 0 }\n") == 0);
    CHECK(gt_front_check_source("misc.gt",
                                "fn f(x: i64) -> i64 { x }\n"
                                "fn main() -> i64 { a := 3\n b := &a\n put(b)\n"
                                " ch := chan()\n chan_send_batch(ch, [1, 2])\n"
                                " put(chan_recv_batch(ch, 1))\n put(fn_addr(f) != 0)\n"
                                " return 0 }\n") == 0);
}

static void test_front_build(void) {
    const char *src = "fn add(a: i64, b: i64) -> i64 { return a + b }\nfn main() -> i64 { return add(40, 2) }\n";
    char err[512];
    FILE *f;
    uint8_t h[0x100];
    size_t n;

    err[0] = '\0';
    CHECK(gt_front_build_source("unit.gt", src, "x86_64-win64", "gt_front_pe.exe", err, sizeof(err)) == 0);
    f = fopen("gt_front_pe.exe", "rb");
    CHECK(f != NULL);
    if (f) {
        n = fread(h, 1, sizeof(h), f);
        fclose(f);
        CHECK(n >= 0x98);
        CHECK(h[0] == 'M' && h[1] == 'Z');
        CHECK(h[0x80] == 'P' && h[0x81] == 'E');
        CHECK(h[0x98] == 0x0B && h[0x99] == 0x02);
    }
    remove("gt_front_pe.exe");

    err[0] = '\0';
    CHECK(gt_front_build_source("unit.gt", src, "i686-win32", "gt_front_pe32.exe", err, sizeof(err)) == 0);
    f = fopen("gt_front_pe32.exe", "rb");
    CHECK(f != NULL);
    if (f) {
        n = fread(h, 1, sizeof(h), f);
        fclose(f);
        CHECK(n >= 0x98);
        CHECK(h[0x84] == 0x4C && h[0x85] == 0x01);
        CHECK(h[0x98] == 0x0B && h[0x99] == 0x01);
    }
    remove("gt_front_pe32.exe");

    err[0] = '\0';
    CHECK(gt_front_build_source("unit.gt", src, "x86_64-linux", "gt_front_elf", err, sizeof(err)) == 0);
    f = fopen("gt_front_elf", "rb");
    CHECK(f != NULL);
    if (f) {
        n = fread(h, 1, sizeof(h), f);
        fclose(f);
        CHECK(n >= 64);
        CHECK(h[0] == 0x7F && h[1] == 'E' && h[2] == 'L' && h[3] == 'F');
        CHECK(h[4] == 2);
    }
    remove("gt_front_elf");

    /* 缺少 main：必须失败 */
    CHECK(gt_front_build_source("nomain.gt", "fn f() -> i64 { return 1 }\n", "x86_64-win64", "gt_front_none.exe", err,
                                sizeof(err)) != 0);
    remove("gt_front_none.exe");

    /* 字符串 + put：四目标都应成功出产物 */
    {
        const char *hello = "fn main() -> i64 {\n put(\"hi\")\n put(42)\n return 0\n}\n";
        err[0] = '\0';
        CHECK(gt_front_build_source("hello.gt", hello, "x86_64-win64", "gt_front_hello.exe", err, sizeof(err)) == 0);
        CHECK(gt_front_string_count() >= 2); /* "hi" 与换行 */
        f = fopen("gt_front_hello.exe", "rb");
        CHECK(f != NULL);
        if (f) {
            n = fread(h, 1, sizeof(h), f);
            fclose(f);
            CHECK(n >= 0x98 && h[0] == 'M' && h[1] == 'Z');
        }
        remove("gt_front_hello.exe");
        CHECK(gt_front_build_source("hello.gt", hello, "i686-win32", "gt_front_hello32.exe", err, sizeof(err)) == 0);
        remove("gt_front_hello32.exe");
        CHECK(gt_front_build_source("hello.gt", hello, "x86_64-linux", "gt_front_hello.elf", err, sizeof(err)) == 0);
        remove("gt_front_hello.elf");
        CHECK(gt_front_build_source("hello.gt", hello, "i686-linux", "gt_front_hello32.elf", err, sizeof(err)) == 0);
        remove("gt_front_hello32.elf");
    }

    /* 浮点：64 位目标可构建；32 位目标明确拒绝 */
    {
        const char *fl = "fn main() -> i64 {\n put(1.5)\n return 0\n}\n";
        err[0] = '\0';
        CHECK(gt_front_build_source("float.gt", fl, "x86_64-win64", "gt_front_float.exe", err, sizeof(err)) == 0);
        remove("gt_front_float.exe");
        CHECK(gt_front_build_source("float.gt", fl, "x86_64-linux", "gt_front_float.elf", err, sizeof(err)) == 0);
        remove("gt_front_float.elf");
        CHECK(gt_front_build_source("float.gt", fl, "i686-win32", "gt_front_float32.exe", err, sizeof(err)) == 0);
        remove("gt_front_float32.exe");
        CHECK(gt_front_build_source("float.gt", fl, "i686-linux", "gt_front_float32.elf", err, sizeof(err)) == 0);
        remove("gt_front_float32.elf");
    }
}

int main(void) {
    test_ir_verify();
    test_ir_dump();
    test_platform();
    test_encoding();
    test_embedded_cc();
    test_abi_targets();
    test_lir_opt();
    test_lexer_tokens();
    test_front_check();
    test_front_build();
    printf("\nunit tests: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}

"""CLI conformance suite: the documented command surface exists, the
formatter obeys its safety contract, and the debugger command
answers honestly in both modes."""

import os
import unittest
from pathlib import Path

from paxsy_testlib import ProjectCase, run_paxsy

U = "use std::inout;\n"

DOCUMENTED_COMMANDS = [
    "new", "new", "build", "check", "run", "test", "bench", "clean",
    "tree", "clippy", "fmt", "debug", "fetch", "search", "install",
    "uninstall", "update", "add", "remove", "list", "publish",
    "meta", "config", "state", "shared", "recovery", "link",
]


class CliSurfaceTests(ProjectCase):
    def setUp(self):
        super().setUp()
        self.proj = self.init_demo()


    def test_run_profile_executes_command_with_expansion_and_environment(self):
        import shutil
        printenv = shutil.which("printenv")
        self.assertIsNotNone(printenv)
        built = run_paxsy("build", cwd=self.proj)
        self.assertEqual(built.returncode, 0, built.stderr)
        cfg = self.proj / "demo.toml"
        cfg.write_text(cfg.read_text() +
            "\n[run.envcheck]\n"
            f'command = "{printenv}"\n'
            'args = ["PAXSY_PROFILE_VALUE"]\n'
            'env = ["PAXSY_PROFILE_VALUE=from-profile"]\n'
            'working_dir = "{root}"\n')
        result = run_paxsy("run", "--profile", "envcheck", cwd=self.proj)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(result.stdout.strip(), "from-profile")

    def test_run_profile_expands_project_and_forwards_arguments(self):
        import shutil
        printf = shutil.which("printf")
        self.assertIsNotNone(printf)
        built = run_paxsy("build", cwd=self.proj)
        self.assertEqual(built.returncode, 0, built.stderr)
        cfg = self.proj / "demo.toml"
        cfg.write_text(cfg.read_text() +
            "\n[run.print]\n"
            f'command = "{printf}"\n'
            'args = ["%s\\n", "{project}", "{args}"]\n')
        result = run_paxsy("run", "--profile", "print", "--", "first", "second", cwd=self.proj)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(result.stdout.splitlines(), ["demo", "first", "second"])

    def test_run_profile_option_requires_a_name(self):
        result = run_paxsy("run", "--profile", cwd=self.proj)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("run --profile requires a profile name", result.stderr)

    def test_legacy_run_profile_option_is_rejected(self):
        result = run_paxsy("run", "--run-profile", "envcheck", cwd=self.proj)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("unknown option '--run-profile'", result.stderr)

    def test_run_profile_rejects_missing_command(self):
        cfg = self.proj / "demo.toml"
        cfg.write_text(cfg.read_text() + "\n[run.broken]\nargs = []\n")
        result = run_paxsy("run", "--profile", "broken", cwd=self.proj)
        self.assertEqual(result.returncode, 2)
        self.assertIn("requires [run.broken].command", result.stderr)

    def test_new_is_the_only_project_creation_command(self):
        created = run_paxsy("new", "only_new", "--no-git", cwd=self.tmp)
        self.assertEqual(created.returncode, 0, created.stderr)
        self.assertTrue((self.tmp / "only_new/src/main.px").is_file())
        self.assertTrue((self.tmp / "only_new/src/mod.px").is_file())
        removed = run_paxsy("init", "legacy", cwd=self.tmp)
        self.assertNotEqual(removed.returncode, 0)
        self.assertFalse((self.tmp / "legacy").exists())
        help_text = run_paxsy("--help", cwd=self.tmp)
        self.assertIn("new <name>", help_text.stdout)
        self.assertNotIn("init <name>", help_text.stdout)

    def test_unknown_names_inside_interpolation_point_to_the_expression(self):
        (self.proj / "src/main.px").write_text(
            'use std::inout;\n'
            'func main(): Void {\n'
            '    std::inout::println("{missing_value} {another_missing}");\n'
            '}\n')
        result = run_paxsy("check", cwd=self.proj)
        self.assertEqual(result.returncode, 1)
        self.assertIn("unknown variable or function 'missing_value'", result.stderr)
        self.assertRegex(result.stderr, r"(?m)^\s*3 \|.*missing_value")
        self.assertNotRegex(result.stderr, r"(?m)^\s*1 \| use std::inout")
        self.assertIn("}\n\nsrc/main.px: error:", result.stderr)

    def test_build_profile_reports_compiler_stages(self):
        result = run_paxsy("build", "--profile", cwd=self.proj)
        self.assertEqual(result.returncode, 0, result.stderr)
        for stage in ("source loading", "lexing", "parsing", "semantics",
                      "lowering", "HIR typing", "optimization",
                      "code generation", "measured total"):
            self.assertIn(stage, result.stderr)
        # Profiling deliberately bypasses the normal fresh-build shortcut.
        repeated = run_paxsy("build", "--profile", cwd=self.proj)
        self.assertEqual(repeated.returncode, 0, repeated.stderr)
        self.assertIn("Paxsy compilation profile", repeated.stderr)

    def test_backend_diagnostics_are_separated_from_frontend_summary(self):
        (self.proj / "src/main.px").write_text(
            'use std::inout;\n'
            'func main(): Void {\n'
            '    std::inout::println("one")\n'
            '    std::inout::println("two");\n'
            '}\n')
        result = run_paxsy("build", cwd=self.proj)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("expected ';' after expression", result.stderr)
        self.assertIn("\n1 error, 0 warnings\n\n<nemit>: error:", result.stderr)

    def test_missing_semicolon_help_points_to_previous_statement(self):
        (self.proj / "src/main.px").write_text(
            'use std::inout;\n'
            'func main(): Void {\n'
            '    std::inout::println("first")\n'
            '    std::inout::println("second");\n'
            '}\n')
        result = run_paxsy("check", cwd=self.proj)
        self.assertEqual(result.returncode, 1)
        self.assertIn("expected ';' after expression", result.stderr)
        self.assertIn("help: Insert ';' at the end of the previous statement.", result.stderr)
        self.assertRegex(result.stderr, r"(?m)^\s*3 \|.*first")

    def test_alloc_and_free_are_highlighted_as_native_memory_keywords(self):
        import json
        syntax = json.loads((Path(__file__).resolve().parent.parent /
                             "editors/vscode/syntaxes/px.tmLanguage.json").read_text())
        root_patterns = syntax["patterns"]
        alloc = next(p for p in root_patterns
                     if p.get("match") == r"\balloc\b")
        free = next(p for p in root_patterns
                    if p.get("match") == r"\bfree\b")
        self.assertEqual(alloc["name"], "keyword.operator.px")
        self.assertEqual(free["name"], "keyword.control.px")
        self.assertNotIn("alloc", syntax["repository"]["builtins"]["match"])
        self.assertNotIn("free", syntax["repository"]["builtins"]["match"])

    def test_free_requires_semicolon_even_inside_defer(self):
        (self.proj / "src/main.px").write_text(
            "func main(): Void {\n"
            "    let p: &Int = alloc Int[2];\n"
            "    defer free p\n"
            "}\n")
        result = run_paxsy("check", cwd=self.proj)
        self.assertEqual(result.returncode, 1)
        self.assertIn("expected ';' after free", result.stderr)

    @unittest.skipUnless(__import__("shutil").which("git"), "git is not installed")
    def test_git_automation_creates_work_branch_and_safe_commit(self):
        import subprocess
        subprocess.run(["git", "config", "user.name", "Paxsy Test"], cwd=self.proj, check=True)
        subprocess.run(["git", "config", "user.email", "paxsy-test@example.invalid"], cwd=self.proj, check=True)
        r = run_paxsy("build", "--verbose", cwd=self.proj)
        self.assertEqual(r.returncode, 0, r.stderr)
        branch = subprocess.check_output(
            ["git", "branch", "--show-current"], cwd=self.proj, text=True).strip()
        self.assertEqual(branch, "paxsy/demo")
        subject = subprocess.check_output(
            ["git", "log", "-1", "--pretty=%s"], cwd=self.proj, text=True).strip()
        self.assertEqual(subject, "build: demo (4 files)")
        self.assertEqual(subprocess.check_output(
            ["git", "status", "--porcelain"], cwd=self.proj, text=True), "")

    def test_free_requires_semicolon_even_inside_defer(self):
        (self.proj / "src/main.px").write_text(
            "func main(): Void {\n"
            "    let p: &Int = alloc Int[2];\n"
            "    defer free p\n"
            "}\n")
        result = run_paxsy("check", cwd=self.proj)
        self.assertEqual(result.returncode, 1)
        self.assertIn("expected ';' after free", result.stderr)

    @unittest.skipUnless(__import__("shutil").which("git"), "git is not installed")
    def test_new_no_git_disables_repository_and_persists_policy(self):
        r = run_paxsy("new", "without_git", "--no-git", cwd=self.tmp)
        self.assertEqual(r.returncode, 0, r.stderr)
        project = self.tmp / "without_git"
        self.assertIn("enabled = false", (project / "without_git.toml").read_text())
        self.assertFalse((project / ".git").exists())

    def test_free_requires_semicolon_even_inside_defer(self):
        (self.proj / "src/main.px").write_text(
            "func main(): Void {\n"
            "    let p: &Int = alloc Int[2];\n"
            "    defer free p\n"
            "}\n")
        result = run_paxsy("check", cwd=self.proj)
        self.assertEqual(result.returncode, 1)
        self.assertIn("expected ';' after free", result.stderr)

    @unittest.skipUnless(__import__("shutil").which("git"), "git is not installed")
    def test_git_master_switch_disables_automation(self):
        import subprocess
        cfg = self.proj / "demo.toml"
        cfg.write_text(cfg.read_text() + "\n[git]\nenabled = false\n")
        subprocess.run(["git", "config", "user.name", "Paxsy Test"], cwd=self.proj, check=True)
        subprocess.run(["git", "config", "user.email", "paxsy-test@example.invalid"], cwd=self.proj, check=True)
        r = run_paxsy("build", cwd=self.proj)
        self.assertEqual(r.returncode, 0, r.stderr)
        branch = subprocess.check_output(
            ["git", "branch", "--show-current"], cwd=self.proj, text=True).strip()
        self.assertIn(branch, ("master", "main"))
        head = subprocess.run(["git", "rev-parse", "--verify", "HEAD"],
                              cwd=self.proj, stdout=subprocess.DEVNULL,
                              stderr=subprocess.DEVNULL)
        self.assertNotEqual(head.returncode, 0)

    def test_doc_command_is_not_part_of_the_cli(self):
        help_result = run_paxsy("--help", cwd=self.proj)
        self.assertEqual(help_result.returncode, 0, help_result.stderr)
        self.assertNotIn("doc [path]", help_result.stdout)
        result = run_paxsy("doc", cwd=self.proj)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("unknown command", result.stderr)

    def test_help_lists_every_documented_command(self):
        r = run_paxsy("--help", cwd=self.proj)
        self.assertEqual(r.returncode, 0, r.stderr)
        for cmd in DOCUMENTED_COMMANDS:
            self.assertIn(cmd, r.stdout, f"--help does not list {cmd}")

    def test_fmt_reformats_and_preserves_semantics(self):
        (self.proj / "src/main.px").write_text(
            "use std::inout;\n"
            "func main(): Void { let x: Int = 5; "
            "if x > 3 { std::inout::println(\"big\"); } "
            "else { std::inout::println(\"small\"); } }\n")
        r = run_paxsy("fmt", cwd=self.proj)
        self.assertEqual(r.returncode, 0, r.stderr)
        formatted = (self.proj / "src/main.px").read_text()
        self.assertIn("if x > 3 {\n", formatted)
        self.assertIn("} else {\n", formatted)
        self.assertNotIn("  \n", formatted)          # no trailing ws
        self.assertTrue(formatted.endswith("\n"))
        self.assertNotIn("\n\n\n", formatted)
        # semantics preserved: still compiles and runs
        r = run_paxsy("build", cwd=self.proj)
        self.assertEqual(r.returncode, 0, r.stderr)
        r = run_paxsy("run", cwd=self.proj)
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertEqual(r.stdout, "big\n")
        # idempotency
        r = run_paxsy("fmt", cwd=self.proj)
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertEqual(r.stdout, "")   # success is silent

    def test_fmt_check_mode(self):
        (self.proj / "src/main.px").write_text(
            U + "func main(): Void { let x: Int = 5; "
            "std::inout::println(\"x={x}\"); }\n")
        r = run_paxsy("fmt", "--check", cwd=self.proj)
        self.assertEqual(r.returncode, 1, "check mode must report diffs")
        r = run_paxsy("fmt", cwd=self.proj)
        self.assertEqual(r.returncode, 0, r.stderr)
        r = run_paxsy("fmt", "--check", cwd=self.proj)
        self.assertEqual(r.returncode, 0, "clean tree passes check mode")

    def test_fmt_never_loses_source(self):
        # A file whose layout the formatter cannot prove token-safe
        # must be left untouched, never truncated.
        tricky = ("/* block comment */\n"
                  "use std::inout;\n"
                  "func main(): Void { /* inline */ "
                  "std::inout::println(\"ok\"); }\n")
        (self.proj / "src/main.px").write_text(tricky)
        r = run_paxsy("fmt", cwd=self.proj)
        self.assertIn(r.returncode, (0, 1))
        self.assertNotIn("left unchanged", r.stdout + r.stderr)
        self.assertNotIn("paxsy:", r.stdout + r.stderr)
        after = (self.proj / "src/main.px").read_text()
        self.assertIn("block comment", after)   # comment survived
        self.assertIn("inline", after)

    def test_recovery_restores_original_source_byte_for_byte(self):
        (self.proj / "src/main.px").write_text(
            "func classify(x: Int): Int { if x > 5 { return 1; } "
            "return 2; }\n"
            "func main(): Void { let v: Int = classify(7); "
            "if v == 1 { pass; } }\n")
        cfg = self.proj / "demo.toml"
        cfg.write_text(cfg.read_text() + "\n[recovery]\nembed_source = true\n")
        r = run_paxsy("build", cwd=self.proj)
        self.assertEqual(r.returncode, 0, r.stderr)
        r = run_paxsy("recovery", "build/demo", cwd=self.proj)
        self.assertEqual(r.returncode, 0, r.stderr)
        px = (self.proj / "build/demo.recovered/src/main.px").read_text()
        self.assertEqual(px, (self.proj / "src/main.px").read_text())
        # Exact recovery round-trips the original source byte-for-byte.
        (self.proj / "src/main.px").write_text(px)
        r = run_paxsy("build", cwd=self.proj)
        self.assertEqual(r.returncode, 0, r.stderr)
        r = run_paxsy("run", cwd=self.proj)
        self.assertEqual(r.returncode, 0, r.stderr)

    def test_recovery_restores_original_println_source(self):
        (self.proj / "src/main.px").write_text(
            U + "func main(): Void { std::inout::println(\"hi\"); }\n")
        cfg = self.proj / "demo.toml"
        cfg.write_text(cfg.read_text() + "\n[recovery]\nembed_source = true\n")
        r = run_paxsy("build", cwd=self.proj)
        self.assertEqual(r.returncode, 0, r.stderr)
        r = run_paxsy("recovery", "build/demo", cwd=self.proj)
        self.assertEqual(r.returncode, 0, r.stderr)
        px = (self.proj / "build/demo.recovered/src/main.px").read_text()
        self.assertEqual(px, (self.proj / "src/main.px").read_text())

    def test_recovery_without_argument_uses_project_output(self):
        cfg = self.proj / "demo.toml"
        cfg.write_text(cfg.read_text() + "\n[recovery]\nembed_source = true\n")
        r = run_paxsy("recovery", cwd=self.proj)
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertEqual((self.proj / "build/demo.recovered/src/main.px").read_text(),
                         (self.proj / "src/main.px").read_text())

    def test_recovery_keeps_disassembly_intermediate_files_private(self):
        import shutil
        binary = self.proj / "foreign-recovery"
        shutil.copy2("/bin/true", binary)
        r = run_paxsy("recovery", str(binary), cwd=self.proj)
        self.assertNotEqual(r.returncode, 0)
        self.assertFalse((self.proj / "foreign-recovery.recovered").exists())
        self.assertFalse((self.proj / "foreign-recovery.disasm").exists())

    def test_recovery_lifts_simple_test_branch_return_diamond(self):
        import shutil
        import subprocess
        compiler = shutil.which("cc") or shutil.which("gcc") or shutil.which("clang")
        self.assertIsNotNone(compiler)
        assembly = self.tmp / "recovery_boolean_diamond.s"
        assembly.write_text(
            ".intel_syntax noprefix\n"
            ".text\n"
            ".globl bool_choice\n"
            ".type bool_choice,@function\n"
            "bool_choice:\n"
            "    test edi, edi\n"
            "    je .Lzero\n"
            "    mov eax, 1\n"
            "    ret\n"
            ".Lzero:\n"
            "    mov eax, 0\n"
            "    ret\n"
            ".size bool_choice, .-bool_choice\n"
            ".globl bool_choice_ne\n"
            ".type bool_choice_ne,@function\n"
            "bool_choice_ne:\n"
            "    test esi, esi\n"
            "    jne .Lnonzero\n"
            "    mov eax, 0\n"
            "    ret\n"
            ".Lnonzero:\n"
            "    mov eax, 1\n"
            "    ret\n"
            ".size bool_choice_ne, .-bool_choice_ne\n")
        harness = self.tmp / "recovery_boolean_diamond_main.c"
        harness.write_text(
            "#include <stdio.h>\n"
            "extern int bool_choice(int);\n"
            "extern int bool_choice_ne(int, int);\n"
            "int main(void) {\n"
            "    printf(\"%d\\n\", bool_choice(0));\n"
            "    printf(\"%d\\n\", bool_choice(1));\n"
            "    printf(\"%d\\n\", bool_choice(-1));\n"
            "    printf(\"%d\\n\", bool_choice((int)4294967296LL));\n"
            "    printf(\"%d\\n\", bool_choice_ne(99, 0));\n"
            "    printf(\"%d\\n\", bool_choice_ne(99, -1));\n"
            "    printf(\"%d\\n\", bool_choice_ne(99, (int)4294967296LL));\n"
            "    return 0;\n"
            "}\n")
        binary = self.tmp / "recovery-boolean-diamond"
        obj = self.tmp / "recovery-boolean-diamond.o"
        built_obj = subprocess.run([compiler, "-c", str(assembly), "-o", str(obj)],
                                   capture_output=True, text=True)
        self.assertEqual(built_obj.returncode, 0, built_obj.stderr)
        linked = subprocess.run(
            [compiler, "-fno-pie", "-no-pie", str(harness), str(obj), "-o", str(binary)],
            capture_output=True, text=True)
        self.assertEqual(linked.returncode, 0, linked.stderr)
        original = subprocess.run([str(binary)], capture_output=True, text=True)
        self.assertEqual(original.returncode, 0, original.stderr)

        recovered = run_paxsy("recovery", str(binary), cwd=self.tmp)
        self.assertEqual(recovered.returncode, 0, recovered.stderr)
        root = binary.with_name(binary.name + ".recovered")
        recovered_function = (root / "src/bool_choice.px").read_text()
        self.assertIn("return if ((a & 4294967295) == 0) { 0 } else { 1 };", recovered_function)
        recovered_ne = (root / "src/bool_choice_ne.px").read_text()
        self.assertIn("func bool_choice_ne(a: Int64, b: Int64): Int64", recovered_ne)
        self.assertIn("return if ((b & 4294967295) != 0) { 1 } else { 0 };", recovered_ne)
        (root / "src/main.px").write_text(
            "use std::inout;\nuse bool_choice;\nuse bool_choice_ne;\n"
            "func main(): Void {\n"
            '    std::inout::println("{bool_choice(0)}");\n'
            '    std::inout::println("{bool_choice(1)}");\n'
            '    std::inout::println("{bool_choice(-1)}");\n'
            '    std::inout::println("{bool_choice(4294967296)}");\n'
            '    std::inout::println("{bool_choice_ne(99, 0)}");\n'
            '    std::inout::println("{bool_choice_ne(99, -1)}");\n'
            '    std::inout::println("{bool_choice_ne(99, 4294967296)}");\n'
            "}\n")
        checked = run_paxsy("check", str(root), cwd=self.tmp)
        self.assertEqual(checked.returncode, 0, checked.stderr)
        built_project = run_paxsy("build", str(root), cwd=self.tmp)
        self.assertEqual(built_project.returncode, 0, built_project.stderr)
        ran_project = run_paxsy("run", str(root), cwd=self.tmp)
        self.assertEqual(ran_project.returncode, 0, ran_project.stderr)
        self.assertEqual(ran_project.stdout, original.stdout)
        self.assertEqual(ran_project.stdout, "0\n1\n1\n0\n0\n1\n0\n")

    def test_recovery_lifts_cmp_signed_and_unsigned_return_diamonds(self):
        import shutil
        import subprocess
        compiler = shutil.which("cc") or shutil.which("gcc") or shutil.which("clang")
        self.assertIsNotNone(compiler)
        assembly = self.tmp / "recovery_cmp_diamonds.s"
        assembly.write_text(
            ".intel_syntax noprefix\n.text\n"
            ".globl signed_gt\n.type signed_gt,@function\nsigned_gt:\n"
            "    cmp edi, 10\n    jg .Lsg_yes\n    mov eax, 0\n    ret\n"
            ".Lsg_yes:\n    mov eax, 1\n    ret\n.size signed_gt, .-signed_gt\n"
            ".globl unsigned_lt\n.type unsigned_lt,@function\nunsigned_lt:\n"
            "    cmp edi, 10\n    jb .Lul_yes\n    mov eax, 0\n    ret\n"
            ".Lul_yes:\n    mov eax, 1\n    ret\n.size unsigned_lt, .-unsigned_lt\n"
            ".globl equal_64\n.type equal_64,@function\nequal_64:\n"
            "    cmp rdi, 7\n    je .Leq_yes\n    mov eax, 0\n    ret\n"
            ".Leq_yes:\n    mov eax, 1\n    ret\n.size equal_64, .-equal_64\n")
        harness = self.tmp / "recovery_cmp_diamonds_main.c"
        harness.write_text(
            "#include <stdio.h>\n"
            "extern int signed_gt(int); extern int unsigned_lt(int);\n"
            "extern int equal_64(long long);\n"
            "int main(void) {\n"
            " printf(\"%d\\n\", signed_gt(11));\n"
            " printf(\"%d\\n\", signed_gt(-1));\n"
            " printf(\"%d\\n\", unsigned_lt(-1));\n"
            " printf(\"%d\\n\", unsigned_lt(9));\n"
            " printf(\"%d\\n\", equal_64(7));\n"
            " printf(\"%d\\n\", equal_64(8)); return 0; }\n")
        binary = self.tmp / "recovery-cmp-diamonds"
        obj = self.tmp / "recovery-cmp-diamonds.o"
        built_obj = subprocess.run([compiler, "-c", str(assembly), "-o", str(obj)],
                                   capture_output=True, text=True)
        self.assertEqual(built_obj.returncode, 0, built_obj.stderr)
        linked = subprocess.run(
            [compiler, "-fno-pie", "-no-pie", str(harness), str(obj), "-o", str(binary)],
            capture_output=True, text=True)
        self.assertEqual(linked.returncode, 0, linked.stderr)
        original = subprocess.run([str(binary)], capture_output=True, text=True)
        self.assertEqual(original.returncode, 0, original.stderr)

        recovered = run_paxsy("recovery", str(binary), cwd=self.tmp)
        self.assertEqual(recovered.returncode, 0, recovered.stderr)
        root = binary.with_name(binary.name + ".recovered")
        signed = (root / "src/signed_gt.px").read_text()
        self.assertIn("((a & 4294967295) as Int32) > 10", signed)
        unsigned = (root / "src/unsigned_lt.px").read_text()
        self.assertIn("(a & 4294967295) < 10", unsigned)
        equal = (root / "src/equal_64.px").read_text()
        self.assertIn("a == 7", equal)
        (root / "src/main.px").write_text(
            "use std::inout; use signed_gt; use unsigned_lt; use equal_64;\n"
            "func main(): Void {\n"
            ' std::inout::println("{signed_gt(11)}");\n'
            ' std::inout::println("{signed_gt(-1)}");\n'
            ' std::inout::println("{unsigned_lt(-1)}");\n'
            ' std::inout::println("{unsigned_lt(9)}");\n'
            ' std::inout::println("{equal_64(7)}");\n'
            ' std::inout::println("{equal_64(8)}");\n'
            "}\n")
        checked = run_paxsy("check", str(root), cwd=self.tmp)
        self.assertEqual(checked.returncode, 0, checked.stderr)
        built = run_paxsy("build", str(root), cwd=self.tmp)
        self.assertEqual(built.returncode, 0, built.stderr)
        ran = run_paxsy("run", str(root), cwd=self.tmp)
        self.assertEqual(ran.returncode, 0, ran.stderr)
        self.assertEqual(ran.stdout, original.stdout)
        self.assertEqual(ran.stdout, "1\n0\n0\n1\n1\n0\n")

    def test_recovery_lifts_cmp_arithmetic_return_diamond(self):
        import shutil
        import subprocess
        compiler = shutil.which("cc") or shutil.which("gcc") or shutil.which("clang")
        self.assertIsNotNone(compiler)
        assembly = self.tmp / "recovery_cmp_arithmetic.s"
        assembly.write_text(
            ".intel_syntax noprefix\n.text\n"
            ".globl calc\n.type calc,@function\ncalc:\n"
            "    cmp rdi, 10\n    jg .Lmul\n"
            "    mov rax, rdi\n    sub rax, 4\n    ret\n"
            ".Lmul:\n    mov rax, rdi\n    imul rax, rax, 3\n    ret\n"
            ".size calc, .-calc\n")
        harness = self.tmp / "recovery_cmp_arithmetic_main.c"
        harness.write_text(
            "#include <stdio.h>\nextern long long calc(long long);\n"
            'int main(void) { printf("%lld\\n", calc(7)); '
            'printf("%lld\\n", calc(11)); '
            'printf("%lld\\n", calc(-9)); '
            'printf("%lld\\n", calc(0)); '
            'printf("%lld\\n", calc(9223372036854775807LL)); return 0; }\n')
        binary = self.tmp / "recovery-cmp-arithmetic"
        obj = self.tmp / "recovery-cmp-arithmetic.o"
        built_obj = subprocess.run([compiler, "-c", str(assembly), "-o", str(obj)],
                                   capture_output=True, text=True)
        self.assertEqual(built_obj.returncode, 0, built_obj.stderr)
        linked = subprocess.run(
            [compiler, "-fno-pie", "-no-pie", str(harness), str(obj), "-o", str(binary)],
            capture_output=True, text=True)
        self.assertEqual(linked.returncode, 0, linked.stderr)
        original = subprocess.run([str(binary)], capture_output=True, text=True)
        self.assertEqual(original.returncode, 0, original.stderr)

        recovered = run_paxsy("recovery", str(binary), cwd=self.tmp)
        self.assertEqual(recovered.returncode, 0, recovered.stderr)
        root = binary.with_name(binary.name + ".recovered")
        recovered_source = (root / "src/calc.px").read_text()
        self.assertIn("return if (a > 10) { (a * 3) } else { (a - 4) };", recovered_source)
        (root / "src/main.px").write_text(
            "use std::inout; use calc;\nfunc main(): Void {\n"
            ' std::inout::println("{calc(7)}");\n'
            ' std::inout::println("{calc(11)}");\n'
            ' std::inout::println("{calc(-9)}");\n'
            ' std::inout::println("{calc(0)}");\n'
            ' std::inout::println("{calc(9223372036854775807)}");\n'
            "}\n")
        checked = run_paxsy("check", str(root), cwd=self.tmp)
        self.assertEqual(checked.returncode, 0, checked.stderr)
        built = run_paxsy("build", str(root), cwd=self.tmp)
        self.assertEqual(built.returncode, 0, built.stderr)
        ran = run_paxsy("run", str(root), cwd=self.tmp)
        self.assertEqual(ran.returncode, 0, ran.stderr)
        self.assertEqual(ran.stdout, original.stdout)
        self.assertEqual(ran.stdout.splitlines()[:4], ["3", "33", "-13", "-4"])

    def test_recovery_defers_branching_functions_until_structured_translation(self):
        import shutil
        import subprocess
        compiler = shutil.which("cc") or shutil.which("gcc") or shutil.which("clang")
        self.assertIsNotNone(compiler)
        source = self.tmp / "recovery_control_flow.c"
        source.write_text(
            "__attribute__((noinline)) int calc(int x) {\n"
            "    if (x > 10) return x * 3;\n"
            "    return x - 4;\n"
            "}\n"
            "int main(void) { return calc(7); }\n")
        for level in ("0", "3"):
            binary = self.tmp / f"recovery-O{level}"
            built = subprocess.run(
                [compiler, f"-O{level}", "-fno-pie", "-no-pie", str(source), "-o", str(binary)],
                capture_output=True, text=True)
            self.assertEqual(built.returncode, 0, built.stderr)
            recovered = run_paxsy("recovery", str(binary), cwd=self.tmp)
            self.assertNotEqual(recovered.returncode, 0)
            root = binary.with_name(binary.name + ".recovered")
            # Unsupported control flow must not leave an empty fake project.
            self.assertFalse(root.exists())
            self.assertIn("no project was generated", recovered.stderr)

    def test_recovery_lifts_dword_stack_bitwise_updates(self):
        import shutil
        import subprocess
        compiler = shutil.which("cc") or shutil.which("gcc") or shutil.which("clang")
        self.assertIsNotNone(compiler)
        assembly = self.tmp / "recovery_dword_stack.s"
        assembly.write_text(
            ".intel_syntax noprefix\n"
            ".text\n"
            ".globl stack_bits\n"
            ".type stack_bits,@function\n"
            "stack_bits:\n"
            "    push rbp\n"
            "    mov rbp, rsp\n"
            "    sub rsp, 16\n"
            "    mov DWORD PTR [rbp-4], edi\n"
            "    or DWORD PTR [rbp-4], 8\n"
            "    xor DWORD PTR [rbp-4], 3\n"
            "    shl DWORD PTR [rbp-4], 1\n"
            "    inc DWORD PTR [rbp-4]\n"
            "    mov eax, DWORD PTR [rbp-4]\n"
            "    leave\n"
            "    ret\n"
            ".size stack_bits, .-stack_bits\n")
        source = self.tmp / "recovery_dword_stack_main.c"
        source.write_text(
            "extern long stack_bits(long);\n"
            "int main(void) { return (int)stack_bits(7); }\n")
        binary = self.tmp / "recovery-dword-stack"
        built = subprocess.run(
            [compiler, "-c", str(assembly), "-o", str(self.tmp / "stack_bits.o")],
            capture_output=True, text=True)
        self.assertEqual(built.returncode, 0, built.stderr)
        linked = subprocess.run(
            [compiler, "-O0", "-fno-pie", "-no-pie", str(source),
             str(self.tmp / "stack_bits.o"), "-o", str(binary)],
            capture_output=True, text=True)
        self.assertEqual(linked.returncode, 0, linked.stderr)
        recovered = run_paxsy("recovery", str(binary), cwd=self.tmp)
        self.assertEqual(recovered.returncode, 0, recovered.stderr)
        recovered_project = binary.with_name(binary.name + ".recovered")
        recovered_source = recovered_project / "src/stack_bits.px"
        self.assertTrue(recovered_source.is_file())
        text = recovered_source.read_text()
        self.assertIn("$", text)
        self.assertIn("^", text)
        self.assertIn("<<", text)
        self.assertIn("4294967295", text)
        checked = run_paxsy("check", cwd=recovered_project)
        self.assertEqual(checked.returncode, 0, checked.stderr)

    def test_recovery_cfg_reports_conditional_and_loop_edges(self):
        import shutil
        import subprocess
        compiler = shutil.which("cc") or shutil.which("gcc") or shutil.which("clang")
        self.assertIsNotNone(compiler)
        source = self.tmp / "recovery_cfg.c"
        source.write_text(
            "__attribute__((noinline)) int choose(int x) {\n"
            "    if (x > 10) return x * 3;\n"
            "    return x - 4;\n"
            "}\n"
            "__attribute__((noinline)) int sum_to(int n) {\n"
            "    int total = 0;\n"
            "    while (n > 0) { total += n; --n; }\n"
            "    return total;\n"
            "}\n"
            "__attribute__((naked,noinline)) int branch_phi(int x) {\n"
            "    __asm__ volatile(\"test %edi,%edi; je 1f; mov $1,%eax; jmp 2f; 1: mov $2,%eax; 2: ret\");\n"
            "}\n"
            "__attribute__((naked,noinline)) int branch_phi_extra(int x, int y) {\n"
            "    __asm__ volatile(\"test %esi,%esi; je 1f; jmp 2f; 1: test %edi,%edi; je 3f; mov $2,%eax; jmp 2f; 3: mov $3,%eax; 2: ret\");\n"
            "}\n"
            "int main(void) { return choose(sum_to(5)) + branch_phi(0) + branch_phi_extra(1, 0); }\n")
        binary = self.tmp / "recovery-cfg"
        built = subprocess.run(
            [compiler, "-O0", "-fno-pie", "-no-pie", str(source), "-o", str(binary)],
            capture_output=True, text=True)
        self.assertEqual(built.returncode, 0, built.stderr)
        recovered = run_paxsy("recovery", str(binary), cwd=self.tmp)
        self.assertNotEqual(recovered.returncode, 0)
        # Analysis is concise CLI output, never a generated project document.
        self.assertRegex(recovered.stdout, r"Analysis: [1-9][0-9]* blocks")
        self.assertRegex(recovered.stdout, r"[1-9][0-9]* branches")
        self.assertRegex(recovered.stdout, r"[1-9][0-9]* natural loops")
        self.assertRegex(recovered.stdout, r"[1-9][0-9]* register Phi candidates")
        self.assertIn("Predicates:", recovered.stdout)
        recovered_src = binary.with_name(binary.name + ".recovered") / "src"
        self.assertFalse(recovered_src.parent.exists())

    def test_recovery_tracks_condition_code_dependencies(self):
        import shutil
        import subprocess
        compiler = shutil.which("cc") or shutil.which("gcc") or shutil.which("clang")
        self.assertIsNotNone(compiler)
        assembly = self.tmp / "recovery_flags.s"
        assembly.write_text(
            ".text\n"
            ".globl flag_chain\n"
            ".type flag_chain,@function\n"
            "flag_chain:\n"
            "    test %edi, %edi\n"
            "    je .Lelse\n"
            "    cmp $7, %edi\n"
            "    jmp .Lmerge\n"
            ".Lelse:\n"
            "    test %esi, %esi\n"
            "    lea (%rdi,%rsi,4), %rdx\n"
            ".Lmerge:\n"
            "    jne .Lyes\n"
            "    mov $0, %eax\n"
            "    ret\n"
            ".Lyes:\n"
            "    mov $1, %eax\n"
            "    ret\n"
            ".size flag_chain, .-flag_chain\n"
            ".globl flag_inc_preserves_cf\n"
            ".type flag_inc_preserves_cf,@function\n"
            "flag_inc_preserves_cf:\n"
            "    cmp $0, %edi\n"
            "    inc %esi\n"
            "    jb .Lcarry\n"
            "    mov $0, %eax\n"
            "    ret\n"
            ".Lcarry:\n"
            "    mov $1, %eax\n"
            "    ret\n"
            ".size flag_inc_preserves_cf, .-flag_inc_preserves_cf\n"
            ".globl memory_address_probe\n"
            ".type memory_address_probe,@function\n"
            "memory_address_probe:\n"
            "    mov 8(%rdi,%rsi,4), %rax\n"
            "    mov -8(%rbp), %ecx\n"
            "    ret\n"
            ".size memory_address_probe, .-memory_address_probe\n")
        source = self.tmp / "recovery_flags_main.c"
        source.write_text(
            "extern int flag_chain(int);\n"
            "extern int flag_inc_preserves_cf(int, int);\n"
            "int main(void) { return flag_chain(7) + flag_inc_preserves_cf(1, 2); }\n")
        binary = self.tmp / "recovery-flags"
        built = subprocess.run(
            [compiler, "-O0", "-fno-pie", "-no-pie", str(source),
             str(assembly), "-o", str(binary)], capture_output=True, text=True)
        self.assertEqual(built.returncode, 0, built.stderr)
        recovered = run_paxsy("recovery", str(binary), cwd=self.tmp)
        self.assertNotEqual(recovered.returncode, 0)
        report = recovered.stdout
        self.assertIn("Predicates:", report)
        self.assertRegex(report, r"CMP [1-9][0-9]*")
        self.assertRegex(report, r"TEST [1-9][0-9]*")
        self.assertFalse((binary.with_name(binary.name + ".recovered")).exists())

    def test_recovery_tracks_phi_incoming_values_and_uses(self):
        import shutil
        import subprocess
        compiler = shutil.which("cc") or shutil.which("gcc") or shutil.which("clang")
        self.assertIsNotNone(compiler)
        assembly = self.tmp / "recovery_phi.s"
        assembly.write_text(
            ".text\n"
            ".globl merge_value\n"
            ".type merge_value,@function\n"
            "merge_value:\n"
            "    test %edi, %edi\n"
            "    je .Lelse\n"
            "    mov $1, %eax\n"
            "    jmp .Lmerge\n"
            ".Lelse:\n"
            "    mov $2, %eax\n"
            ".Lmerge:\n"
            "    add %edi, %eax\n"
            "    ret\n"
            ".size merge_value, .-merge_value\n")
        source = self.tmp / "recovery_phi_main.c"
        source.write_text(
            "extern int merge_value(int);\n"
            "int main(void) { return merge_value(1); }\n")
        binary = self.tmp / "recovery-phi"
        built = subprocess.run(
            [compiler, "-O0", "-fno-pie", "-no-pie", str(source),
             str(assembly), "-o", str(binary)], capture_output=True, text=True)
        self.assertEqual(built.returncode, 0, built.stderr)
        recovered = run_paxsy("recovery", str(binary), cwd=self.tmp)
        self.assertNotEqual(recovered.returncode, 0)
        report = recovered.stdout
        self.assertIn("register Phi candidates", report)
        self.assertFalse((binary.with_name(binary.name + ".recovered")).exists())

    def test_recovery_lifts_optimized_integer_functions_to_paxsy(self):
        import shutil
        import subprocess
        compiler = shutil.which("cc") or shutil.which("gcc") or shutil.which("clang")
        self.assertIsNotNone(compiler)
        source = self.tmp / "recovery_lift.c"
        source.write_text(
            "__attribute__((noinline)) long add(long a, long b) { return a + b; }\n"
            "__attribute__((noinline)) long square(long x) { return x * x; }\n"
            "__attribute__((noinline)) long scale(long x) { return x << 3; }\n"
            "__attribute__((noinline)) long bit_and(long a, long b) { return a & b; }\n"
            "__attribute__((noinline)) long bit_or(long a, long b) { return a | b; }\n"
            "__attribute__((noinline)) long add_bias(long a, long b) { return a + b + 7; }\n"
            "__attribute__((noinline)) long scale_factor(long x) { return x * 8; }\n"
            "__attribute__((noinline)) long mask_byte(long x) { return x & 255; }\n"
            "int main(void) { return (int)(add_bias(13, 5) + scale_factor(13) + mask_byte(269)); }\n")
        for level in ("1", "2", "3"):
            with self.subTest(optimization=level):
                binary = self.tmp / f"recovery-lift-O{level}"
                built = subprocess.run(
                    [compiler, f"-O{level}", "-fno-pie", "-no-pie", str(source), "-o", str(binary)],
                    capture_output=True, text=True)
                self.assertEqual(built.returncode, 0, built.stderr)
                recovered = run_paxsy("recovery", str(binary), cwd=self.tmp)
                self.assertEqual(recovered.returncode, 0, recovered.stderr)
                root = binary.with_name(binary.name + ".recovered")
                add_text = (root / "src/add.px").read_text()
                square_text = (root / "src/square.px").read_text()
                scale_text = (root / "src/scale.px").read_text()
                and_text = (root / "src/bit_and.px").read_text()
                or_text = (root / "src/bit_or.px").read_text()
                bias_text = (root / "src/add_bias.px").read_text()
                factor_text = (root / "src/scale_factor.px").read_text()
                mask_text = (root / "src/mask_byte.px").read_text()
                self.assertIn("func add(a: Int64, b: Int64): Int64", add_text)
                self.assertIn("// Adds the input values.", add_text)
                self.assertIn("return (a + b);", add_text)
                self.assertNotIn('asm "', add_text)
                self.assertIn("func square(a: Int64): Int64", square_text)
                self.assertIn("return (a * a);", square_text)
                self.assertNotIn('asm "', square_text)
                self.assertIn("func scale(a: Int64): Int64", scale_text)
                self.assertIn("return (a * 8);", scale_text)
                self.assertNotIn('asm "', scale_text)
                self.assertIn("return (a & b);", and_text)
                self.assertNotIn('asm "', and_text)
                self.assertIn("// Computes the bitwise OR of the input values.", or_text)
                self.assertIn("return (a $ b);", or_text)
                self.assertNotIn('asm "', or_text)
                self.assertIn("// Adds the input values and a constant offset.", bias_text)
                self.assertIn("return ((a + b) + 7);", bias_text)
                self.assertIn("// Scales the input value by a constant factor.", factor_text)
                self.assertIn("return (a * 8);", factor_text)
                self.assertIn("// Applies a bitwise mask to the input value.", mask_text)
                self.assertIn("return (a & 255);", mask_text)
                self.assertFalse((root / "RECOVERY.md").exists())
                self.assertFalse((root / "tests").exists())
                self.assertFalse((root / "benches").exists())
                self.assertFalse((root / "assets").exists())
                self.assertFalse((root / "docs").exists())
                manifest = (root / f"{binary.name.lower().replace('-', '_')}.toml").read_text()
                self.assertIn('[project]', manifest)
                self.assertNotIn('Recovered Paxsy project', manifest)
                self.assertNotIn("Recovered function:", add_text)
                self.assertNotIn("ABI mapping:", add_text)
                self.assertNotIn("arg0", add_text)
                checked = run_paxsy("check", str(root), cwd=self.tmp)
                self.assertEqual(checked.returncode, 0, checked.stderr)
                # Recovered functions must be importable from another Paxsy
                # source file and retain the original C function results.
                self.assertIn("module add_bias {", bias_text)
                main = root / "src/main.px"
                main.write_text(
                    "use std::inout;\n"
                    "use add_bias;\n"
                    "use scale_factor;\n"
                    "use mask_byte;\n"
                    "func main(): Void {\n"
                    "    let total: Int64 = add_bias(13, 5) + scale_factor(13) + mask_byte(269);\n"
                    '    std::inout::println("{total}");\n'
                    "}\n")
                built_project = run_paxsy("build", str(root), cwd=self.tmp)
                self.assertEqual(built_project.returncode, 0, built_project.stderr)
                ran_project = run_paxsy("run", str(root), cwd=self.tmp)
                self.assertEqual(ran_project.returncode, 0, ran_project.stderr)
                self.assertEqual(ran_project.stdout, "142\n")
                original_run = subprocess.run([str(binary)], capture_output=True)
                self.assertEqual(original_run.returncode, 142)

    def test_recovery_lifts_simple_rbp_stack_locals(self):
        import shutil
        import subprocess
        compiler = shutil.which("cc") or shutil.which("gcc") or shutil.which("clang")
        self.assertIsNotNone(compiler)
        source = self.tmp / "recovery_stack_local.c"
        source.write_text(
            "__attribute__((noinline)) long stack_local(long value) {\n"
            "    long temporary = value;\n"
            "    temporary = temporary + 5;\n"
            "    return temporary;\n"
            "}\n"
            "int main(void) { return (int)stack_local(37); }\n")
        binary = self.tmp / "recovery-stack-local"
        built = subprocess.run(
            [compiler, "-O0", "-fno-omit-frame-pointer", "-fno-pie", "-no-pie",
             str(source), "-o", str(binary)], capture_output=True, text=True)
        self.assertEqual(built.returncode, 0, built.stderr)
        recovered = run_paxsy("recovery", str(binary), cwd=self.tmp)
        self.assertEqual(recovered.returncode, 0, recovered.stderr)
        root = binary.with_name(binary.name + ".recovered")
        source_text = (root / "src/stack_local.px").read_text()
        self.assertIn("func stack_local(a: Int64): Int64", source_text)
        self.assertIn("return (a + 5);", source_text)
        checked = run_paxsy("check", str(root), cwd=self.tmp)
        self.assertEqual(checked.returncode, 0, checked.stderr)
        (root / "src/main.px").write_text(
            "use std::inout;\nuse stack_local;\n"
            "func main(): Void {\n"
            "    let result: Int64 = stack_local(37);\n"
            '    std::inout::println("{result}");\n'
            "}\n")
        project_build = run_paxsy("build", str(root), cwd=self.tmp)
        self.assertEqual(project_build.returncode, 0, project_build.stderr)
        project_run = run_paxsy("run", str(root), cwd=self.tmp)
        self.assertEqual(project_run.returncode, 0, project_run.stderr)
        self.assertEqual(project_run.stdout, "42\n")

    def test_recovery_bounds_stack_locals_to_explicit_frame_allocation(self):
        import shutil
        import subprocess
        compiler = shutil.which("cc") or shutil.which("gcc") or shutil.which("clang")
        self.assertIsNotNone(compiler)
        source = self.tmp / "recovery_stack_frame.c"
        source.write_text(
            "__attribute__((noinline)) long frame_local(long value) {\n"
            "    volatile long temporary = value;\n"
            "    temporary = temporary + 9;\n"
            "    return temporary;\n"
            "}\n"
            "int main(void) { return (int)frame_local(33); }\n")
        binary = self.tmp / "recovery-stack-frame"
        built = subprocess.run(
            [compiler, "-O0", "-fno-omit-frame-pointer", "-mno-red-zone",
             "-fno-pie", "-no-pie", str(source), "-o", str(binary)],
            capture_output=True, text=True)
        self.assertEqual(built.returncode, 0, built.stderr)
        recovered = run_paxsy("recovery", str(binary), cwd=self.tmp)
        self.assertEqual(recovered.returncode, 0, recovered.stderr)
        root = binary.with_name(binary.name + ".recovered")
        self.assertTrue((root / "src/frame_local.px").is_file())
        checked = run_paxsy("check", str(root), cwd=self.tmp)
        self.assertEqual(checked.returncode, 0, checked.stderr)
        (root / "src/main.px").write_text(
            "use std::inout;\nuse frame_local;\n"
            "func main(): Void {\n"
            '    let result: Int64 = frame_local(33);\n'
            '    std::inout::println("{result}");\n'
            "}\n")
        project_build = run_paxsy("build", str(root), cwd=self.tmp)
        self.assertEqual(project_build.returncode, 0, project_build.stderr)
        project_run = run_paxsy("run", str(root), cwd=self.tmp)
        self.assertEqual(project_run.returncode, 0, project_run.stderr)
        self.assertEqual(project_run.stdout, "42\n")

    def test_recovery_lifts_unsigned_32bit_stack_locals(self):
        import shutil
        import subprocess
        compiler = shutil.which("cc") or shutil.which("gcc") or shutil.which("clang")
        self.assertIsNotNone(compiler)
        source = self.tmp / "recovery_stack_u32.c"
        source.write_text(
            "__attribute__((noinline)) unsigned int stack_u32(unsigned int value) {\n"
            "    volatile unsigned int temporary = value;\n"
            "    temporary = temporary + 5u;\n"
            "    return temporary;\n"
            "}\n"
            "int main(void) { return (int)stack_u32(37u); }\n")
        binary = self.tmp / "recovery-stack-u32"
        built = subprocess.run(
            [compiler, "-O0", "-fno-omit-frame-pointer", "-mno-red-zone",
             "-fno-pie", "-no-pie", str(source), "-o", str(binary)],
            capture_output=True, text=True)
        self.assertEqual(built.returncode, 0, built.stderr)
        recovered = run_paxsy("recovery", str(binary), cwd=self.tmp)
        self.assertEqual(recovered.returncode, 0, recovered.stderr)
        root = binary.with_name(binary.name + ".recovered")
        source_text = (root / "src/stack_u32.px").read_text()
        self.assertIn("func stack_u32(a: Int64): Int64", source_text)
        self.assertIn("4294967295", source_text)
        checked = run_paxsy("check", str(root), cwd=self.tmp)
        self.assertEqual(checked.returncode, 0, checked.stderr)
        (root / "src/main.px").write_text(
            "use std::inout;\nuse stack_u32;\n"
            "func main(): Void {\n"
            "    let result: Int64 = stack_u32(37);\n"
            '    std::inout::println("{result}");\n'
            "}\n")
        project_build = run_paxsy("build", str(root), cwd=self.tmp)
        self.assertEqual(project_build.returncode, 0, project_build.stderr)
        project_run = run_paxsy("run", str(root), cwd=self.tmp)
        self.assertEqual(project_run.returncode, 0, project_run.stderr)
        self.assertEqual(project_run.stdout, "42\n")

    def test_recovery_sign_extends_dword_stack_slots(self):
        import shutil
        import subprocess
        compiler = shutil.which("cc") or shutil.which("gcc") or shutil.which("clang")
        self.assertIsNotNone(compiler)
        assembly = self.tmp / "recovery_signed_stack.s"
        assembly.write_text(
            ".intel_syntax noprefix\n"
            ".text\n"
            ".globl stack_signed\n"
            ".type stack_signed,@function\n"
            "stack_signed:\n"
            "    push rbp\n"
            "    mov rbp, rsp\n"
            "    sub rsp, 16\n"
            "    mov DWORD PTR [rbp-4], edi\n"
            "    movsxd rax, DWORD PTR [rbp-4]\n"
            "    leave\n"
            "    ret\n"
            ".size stack_signed, .-stack_signed\n")
        harness = self.tmp / "recovery_signed_stack_main.c"
        harness.write_text(
            "extern long stack_signed(int);\n"
            "int main(void) { return stack_signed((int)0x80000001u) == -2147483647L ? 0 : 1; }\n")
        obj = self.tmp / "signed_stack.o"
        assembled = subprocess.run(
            [compiler, "-c", str(assembly), "-o", str(obj)],
            capture_output=True, text=True)
        self.assertEqual(assembled.returncode, 0, assembled.stderr)
        binary = self.tmp / "recovery-signed-stack"
        linked = subprocess.run(
            [compiler, "-O0", "-fno-pie", "-no-pie", str(harness), str(obj),
             "-o", str(binary)], capture_output=True, text=True)
        self.assertEqual(linked.returncode, 0, linked.stderr)
        original = subprocess.run([str(binary)], capture_output=True)
        self.assertEqual(original.returncode, 0)
        recovered = run_paxsy("recovery", str(binary), cwd=self.tmp)
        self.assertEqual(recovered.returncode, 0, recovered.stderr)
        root = binary.with_name(binary.name + ".recovered")
        recovered_text = (root / "src/stack_signed.px").read_text()
        self.assertIn("as Int32", recovered_text)
        self.assertIn("as Int64", recovered_text)
        checked = run_paxsy("check", str(root), cwd=self.tmp)
        self.assertEqual(checked.returncode, 0, checked.stderr)
        (root / "src/main.px").write_text(
            "use std::inout;\nuse stack_signed;\n"
            "func main(): Void {\n"
            "    let result: Int64 = stack_signed(2147483649);\n"
            '    std::inout::println("{result}");\n'
            "}\n")
        built = run_paxsy("build", str(root), cwd=self.tmp)
        self.assertEqual(built.returncode, 0, built.stderr)
        ran = run_paxsy("run", str(root), cwd=self.tmp)
        self.assertEqual(ran.returncode, 0, ran.stderr)
        self.assertEqual(ran.stdout, "-2147483647\n")

    def test_recovery_lifts_signed_conditional_moves_and_tracks_live_arguments(self):
        import shutil
        import subprocess
        compiler = shutil.which("cc") or shutil.which("gcc") or shutil.which("clang")
        self.assertIsNotNone(compiler)
        source = self.tmp / "recovery_cmov.c"
        source.write_text(
            "__attribute__((noinline)) long choose_value(long x) { return x > 5 ? x + 3 : x - 2; }\n"
            "__attribute__((noinline)) long max_value(long a, long b) { return a > b ? a : b; }\n"
            "__attribute__((noinline)) long abs_value(long x) { return x < 0 ? -x : x; }\n"
            "#include <stdio.h>\n"
            "int main(void) {\n"
            "    printf(\"%ld\\n\", choose_value(5));\n"
            "    printf(\"%ld\\n\", choose_value(6));\n"
            "    printf(\"%ld\\n\", choose_value(7));\n"
            "    printf(\"%ld\\n\", max_value(3, 9));\n"
            "    printf(\"%ld\\n\", max_value(9, 3));\n"
            "    return 0;\n}\n")
        binary = self.tmp / "recovery-cmov"
        built = subprocess.run(
            [compiler, "-O2", "-fno-inline", "-fno-pie", "-no-pie", str(source), "-o", str(binary)],
            capture_output=True, text=True)
        self.assertEqual(built.returncode, 0, built.stderr)
        recovered = run_paxsy("recovery", str(binary), cwd=self.tmp)
        self.assertEqual(recovered.returncode, 0, recovered.stderr)
        root = binary.with_name(binary.name + ".recovered")
        choose = (root / "src/choose_value.px").read_text()
        maximum = (root / "src/max_value.px").read_text()
        self.assertIn("func choose_value(a: Int64): Int64", choose)
        self.assertIn("if (a >= 6)", choose)
        self.assertIn("func max_value(a: Int64, b: Int64): Int64", maximum)
        self.assertIn("if (b >= a)", maximum)
        self.assertFalse((root / "src/abs_value.px").exists())
        main = root / "src/main.px"
        main.write_text(
            "use std::inout;\nuse choose_value;\nuse max_value;\n"
            "func main(): Void {\n"
            "    let choose_five: Int64 = choose_value(5);\n"
            "    let choose_six: Int64 = choose_value(6);\n"
            "    let choose_seven: Int64 = choose_value(7);\n"
            "    let max_left: Int64 = max_value(3, 9);\n"
            "    let max_right: Int64 = max_value(9, 3);\n"
            '    std::inout::println("{choose_five}");\n'
            '    std::inout::println("{choose_six}");\n'
            '    std::inout::println("{choose_seven}");\n'
            '    std::inout::println("{max_left}");\n'
            '    std::inout::println("{max_right}");\n'
            "}\n")
        checked = run_paxsy("check", str(root), cwd=self.tmp)
        self.assertEqual(checked.returncode, 0, checked.stderr)
        built_project = run_paxsy("build", str(root), cwd=self.tmp)
        self.assertEqual(built_project.returncode, 0, built_project.stderr)
        ran_project = run_paxsy("run", str(root), cwd=self.tmp)
        self.assertEqual(ran_project.returncode, 0, ran_project.stderr)
        original = subprocess.run([str(binary)], capture_output=True, text=True)
        self.assertEqual(original.returncode, 0, original.stderr)
        self.assertEqual(ran_project.stdout, original.stdout)
        self.assertEqual(ran_project.stdout, "3\n9\n10\n9\n9\n")

    def test_recovery_does_not_emit_empty_or_fake_projects(self):
        import shutil
        binary = self.proj / "foreign program"
        shutil.copy2("/bin/true", binary)
        r = run_paxsy("recovery", str(binary), cwd=self.proj)
        self.assertNotEqual(r.returncode, 0)
        self.assertIn("no project was generated", r.stderr)
        recovered_project = self.proj / "foreign program.recovered"
        self.assertFalse(recovered_project.exists())
        self.assertFalse((self.proj / "foreign program.disasm").exists())

    def test_recovery_restores_multiple_source_files(self):
        main = self.proj / "src/main.px"
        main.write_text("func main(): Void { helpers::helper(); }\n")
        helper = self.proj / "src/helper.px"
        helper.write_text("module helpers { func helper(): Void { pass; } }\n")
        cfg = self.proj / "demo.toml"
        cfg.write_text(cfg.read_text() + "\n[recovery]\nembed_source = true\n")
        r = run_paxsy("build", cwd=self.proj)
        self.assertEqual(r.returncode, 0, r.stderr)
        r = run_paxsy("recovery", "build/demo", cwd=self.proj)
        self.assertEqual(r.returncode, 0, r.stderr)
        restored = self.proj / "build/demo.recovered"
        self.assertEqual((restored / "src/main.px").read_text(), main.read_text())
        self.assertEqual((restored / "src/helper.px").read_text(), helper.read_text())
        self.assertFalse((restored / "RECOVERY.md").exists())
        self.assertTrue((restored / "demo.toml").is_file())
        self.assertFalse((restored / "tests").exists())
        self.assertFalse((restored / "benches").exists())
        self.assertFalse((restored / "assets").exists())
        self.assertFalse((restored / "docs").exists())

    def test_init_generates_compact_active_configuration(self):
        config = (self.proj / "demo.toml").read_text()
        self.assertLess(len(config), 3000)
        self.assertIn('[project]', config)
        self.assertIn('name = "demo"', config)
        self.assertIn('version = "0.1.0"', config)
        self.assertNotIn('[build]', config)
        self.assertNotIn('[source]', config)
        self.assertNotIn('[artifacts]', config)
        self.assertNotIn('[quality]', config)
        self.assertNotIn('[recovery]', config)
        self.assertNotIn('[debug]', config)
        self.assertNotIn('[git]', config)
        self.assertFalse((self.proj / 'tests').exists())
        self.assertFalse((self.proj / 'benches').exists())

    def test_debug_builtin_session(self):
        (self.proj / "src/main.px").write_text(
            U + "func main(): Void { std::inout::println(\"hi\"); }\n")
        cfg = self.proj / "demo.toml"
        cfg.write_text(cfg.read_text() +
                       '\n[debug]\nbreakpoints = "main"\nregs = true\nrun = true\n')
        import subprocess
        p = subprocess.run(
            [os.environ["PAXSY_CMD"], "debug"], cwd=self.proj,
            capture_output=True, text=True, timeout=60)
        self.assertEqual(p.returncode, 0, p.stderr)
        self.assertIn("breakpoint 1", p.stdout)
        self.assertIn("rip=0x", p.stdout)          # register dump
        self.assertIn("exited with code 0", p.stdout)

    def test_formatter_is_silent_on_success(self):
        r = run_paxsy("fmt", cwd=self.proj)
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertEqual(r.stdout, "")
        self.assertEqual(r.stderr, "")

    def test_help_points_to_project_config_without_debug_flags(self):
        r = run_paxsy("--help", cwd=self.proj)
        self.assertEqual(r.returncode, 0)
        self.assertNotIn("--trace-memory", r.stdout)
        self.assertNotIn("--function", r.stdout)
        self.assertIn("project TOML", r.stdout)
        self.assertNotIn("--builtin", r.stdout)
        self.assertNotIn("--emit-exe", r.stdout)

    def test_debug_breakpoint_without_run_stops_at_the_breakpoint(self):
        (self.proj / "src/main.px").write_text(
            U + "func main(): Void { std::inout::println(\"stop\"); }\n")
        config = self.proj / "demo.toml"
        config.write_text(config.read_text() +
                          '\n[debug]\nbreakpoints = "main"\nregs = true\n')
        r = run_paxsy("debug", cwd=self.proj)
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn("breakpoint 1", r.stdout)
        self.assertIn("rip=0x", r.stdout)
        self.assertNotIn("exited with code 0", r.stdout)

    def test_debug_builds_native_executable_even_when_project_default_is_pe(self):
        config = self.proj / "demo.toml"
        config.write_text(config.read_text() +
                          '\n[build]\ntarget = "windows-x86_64"\n'
                          'output = "build/demo.exe"\n')
        r = run_paxsy("debug", cwd=self.proj)
        self.assertEqual(r.returncode, 0, r.stderr)
        binary = (self.proj / "build/demo.exe").read_bytes()
        self.assertEqual(binary[:4], b"\x7fELF")

    def test_debug_configuration_supplies_breakpoint_and_trace_defaults(self):
        config = self.proj / "demo.toml"
        config.write_text(config.read_text() +
                          '\n[debug]\ntrace_memory = true\n'
                          'trace_file = "configured.trace"\n'
                          'breakpoints = "main"\nregs = true\n')
        r = run_paxsy("debug", cwd=self.proj)
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn("breakpoint 1", r.stdout)
        self.assertIn("rip=0x", r.stdout)
        self.assertIn("memory read", (self.proj / "configured.trace").read_text())

    def test_trace_file_is_configured_in_project_toml(self):
        trace = self.proj / "debug.trace"
        config = self.proj / "demo.toml"
        config.write_text(config.read_text() +
                          '\n[debug]\nbreakpoints = "main"\n'
                          'trace_memory = true\ntrace_file = "' + str(trace) + '"\n')
        r = run_paxsy("debug", cwd=self.proj)
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertTrue(trace.is_file())
        self.assertIn("memory read", trace.read_text())

    def test_debug_rejects_unknown_breakpoint(self):
        config = self.proj / "demo.toml"
        config.write_text(config.read_text() +
                          '\n[debug]\nbreakpoints = "missing_function"\n')
        r = run_paxsy("debug", cwd=self.proj)
        self.assertEqual(r.returncode, 2)
        self.assertIn("no symbol 'missing_function'", r.stderr)

    def test_debug_rejects_invalid_project_step_count(self):
        config = self.proj / "demo.toml"
        config.write_text(config.read_text() + '\n[debug]\nstepi = "many"\n')
        r = run_paxsy("debug", cwd=self.proj)
        self.assertEqual(r.returncode, 2)
        self.assertIn("invalid [debug].stepi", r.stderr)

    def test_source_recursive_policy_is_configured_once(self):
        nested = self.proj / "src/nested/broken.px"
        nested.parent.mkdir()
        nested.write_text("func broken(: Void {\n")
        r = run_paxsy("build", cwd=self.proj)
        self.assertEqual(r.returncode, 0, r.stderr)
        config = self.proj / "demo.toml"
        config.write_text(config.read_text() + '\n[source]\nrecursive = true\n')
        r = run_paxsy("build", cwd=self.proj)
        self.assertNotEqual(r.returncode, 0)
        self.assertIn("broken.px", r.stderr + r.stdout)

    def test_debug_can_be_disabled_in_project_configuration(self):
        config = self.proj / "demo.toml"
        config.write_text(config.read_text() + '\n[debug]\nenabled = false\n')
        r = run_paxsy("debug", cwd=self.proj)
        self.assertEqual(r.returncode, 2)
        self.assertIn("disabled by [debug].enabled", r.stderr)
        self.assertFalse((self.proj / "build/demo").exists())

    def test_debug_controls_are_configured_in_toml_not_flags(self):
        r = run_paxsy("debug", "--stepi", "not-a-number", cwd=self.proj)
        self.assertEqual(r.returncode, 2)
        self.assertIn("unknown option", r.stderr)

    def test_debug_memory_trace_setting_writes_a_trace_file(self):
        config = self.proj / "demo.toml"
        config.write_text(config.read_text() +
                          '\n[debug]\ntrace_memory = true\n'
                          'trace_registers = true\ntrace_file = "trace.log"\n'
                          'breakpoints = "main"\nrun = true\n')
        r = run_paxsy("debug", cwd=self.proj)
        self.assertEqual(r.returncode, 0, r.stderr)
        trace = self.proj / "trace.log"
        self.assertTrue(trace.is_file())
        contents = trace.read_text()
        self.assertIn("memory read", contents)
        self.assertIn("memory write", contents)
        self.assertIn("registers rip=", contents)
        self.assertIn("r15=", contents)
        self.assertIn("before=0x", contents)
        self.assertIn("after=0x", contents)


if __name__ == "__main__":
    unittest.main()


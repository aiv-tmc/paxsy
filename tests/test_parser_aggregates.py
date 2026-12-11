import unittest

from paxsy_testlib import ProjectCase, run_paxsy


class AggregateParserTests(ProjectCase):
    def test_annotated_tuple_and_pattern_destructuring(self):
        project = self.init_demo()
        (project / "src" / "main.px").write_text('''\
use std::inout;

func main(): Void {
    let n: (Int, Int) = {1, 2};
    let (a, b): Int = n;
    std::inout::println(a);
    std::inout::println(b);
}
''')
        checked = run_paxsy("check", cwd=project)
        self.assertEqual(checked.returncode, 0, checked.stderr + checked.stdout)
        built = run_paxsy("build", cwd=project)
        self.assertEqual(built.returncode, 0, built.stderr + built.stdout)
        executed = run_paxsy("run", cwd=project)
        self.assertEqual(executed.returncode, 0, executed.stderr + executed.stdout)
        self.assertEqual(executed.stdout.strip().splitlines(), ["1", "2"])

    def test_per_binding_annotations_in_tuple_pattern(self):
        project = self.init_demo()
        (project / "src" / "main.px").write_text('''\
use std::inout;

func main(): Void {
    let (small: Int8, wide: Int16) = {6, 7};
    std::inout::println(small + wide);
}
''')
        checked = run_paxsy("check", cwd=project)
        self.assertEqual(checked.returncode, 0, checked.stderr + checked.stdout)
        built = run_paxsy("build", cwd=project)
        self.assertEqual(built.returncode, 0, built.stderr + built.stdout)
        executed = run_paxsy("run", cwd=project)
        self.assertEqual(executed.returncode, 0, executed.stderr + executed.stdout)
        self.assertEqual(executed.stdout.strip(), "13")

    def test_nested_tuple_destructuring_with_inherited_type(self):
        project = self.init_demo()
        (project / "src" / "main.px").write_text('''\
use std::inout;

func main(): Void {
    let inner: (Int, Int) = {10, 20};
    let value = {inner, 30};
    let ((a, b), c): Int = value;
    std::inout::println("{a}|{b}|{c}");
}
''')
        checked = run_paxsy("check", cwd=project)
        self.assertEqual(checked.returncode, 0, checked.stderr + checked.stdout)
        built = run_paxsy("build", cwd=project)
        self.assertEqual(built.returncode, 0, built.stderr + built.stdout)
        executed = run_paxsy("run", cwd=project)
        self.assertEqual(executed.returncode, 0, executed.stderr + executed.stdout)
        self.assertEqual(executed.stdout.strip(), "10|20|30")

    def test_nested_tuple_destructuring_right_branch(self):
        project = self.init_demo()
        (project / "src" / "main.px").write_text('''\
use std::inout;

func main(): Void {
    let inner: (Int, Int) = {20, 30};
    let value = {10, inner};
    let (a, (b, c)) = value;
    std::inout::println("{a}|{b}|{c}");
}
''')
        checked = run_paxsy("check", cwd=project)
        self.assertEqual(checked.returncode, 0, checked.stderr + checked.stdout)
        built = run_paxsy("build", cwd=project)
        self.assertEqual(built.returncode, 0, built.stderr + built.stdout)
        executed = run_paxsy("run", cwd=project)
        self.assertEqual(executed.returncode, 0, executed.stderr + executed.stdout)
        self.assertEqual(executed.stdout.strip(), "10|20|30")

    def test_nested_tuple_literal_with_recursive_context(self):
        project = self.init_demo()
        (project / "src" / "main.px").write_text('''\
use std::inout;

func main(): Void {
    let left: ((Int, Int), Int) = {{1, 2}, 3};
    let right: (Int, (Int, Int)) = {4, {5, 6}};
    let deep: ((Int, (Int, Int)), Int) = {{7, {8, 9}}, 10};
    let ((a, b), c) = left;
    let (d, (e, f)) = right;
    let ((g, (h, i)), j) = deep;
    std::inout::println("{a}|{b}|{c}|{d}|{e}|{f}|{g}|{h}|{i}|{j}");
}
''')
        checked = run_paxsy("check", cwd=project)
        self.assertEqual(checked.returncode, 0, checked.stderr + checked.stdout)
        built = run_paxsy("build", cwd=project)
        self.assertEqual(built.returncode, 0, built.stderr + built.stdout)
        executed = run_paxsy("run", cwd=project)
        self.assertEqual(executed.returncode, 0, executed.stderr + executed.stdout)
        self.assertEqual(executed.stdout.strip(), "1|2|3|4|5|6|7|8|9|10")

    def test_tuple_annotation_rejects_wrong_arity(self):
        project = self.init_demo()
        (project / "src" / "main.px").write_text('''\
func main(): Void {
    let n: (Int, Int) = {1, 2, 3};
}
''')
        checked = run_paxsy("check", cwd=project)
        self.assertNotEqual(checked.returncode, 0, checked.stdout)

    def test_tuple_destructuring_rejects_non_tuple_initializer(self):
        project = self.init_demo()
        (project / "src" / "main.px").write_text('''\
func main(): Void {
    let (a, b) = 42;
}
''')
        checked = run_paxsy("check", cwd=project)
        self.assertNotEqual(checked.returncode, 0, checked.stdout)


if __name__ == "__main__":
    unittest.main()

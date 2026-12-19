package main

import (
	"os"
	"os/exec"
	"path/filepath"
	"strconv"
	"strings"
	"testing"
)

const gcovOutput = `{"current_working_directory": "/p/build", "files": [` +
	`{"file": "/p/src/a.c", "functions": [{"demangled_name": "f", "start_line": 3, "execution_count": 2},` +
	` {"demangled_name": "g", "start_line": 9, "execution_count": 0}],` +
	` "lines": [{"line_number": 3, "count": 2}, {"line_number": 4, "count": 0}, {"line_number": 5, "count": 0},` +
	` {"line_number": 9, "count": 0}]},` +
	`{"file": "../src/a.h", "functions": [], "lines": [{"line_number": 1, "count": 1}]},` +
	`{"file": "/usr/include/stdio.h", "functions": [], "lines": [{"line_number": 1, "count": 5}]},` +
	`{"file": "/p/build/gen.c", "functions": [], "lines": [{"line_number": 1, "count": 5}]}]}
{"current_working_directory": "/p/build", "files": [` +
	`{"file": "/p/src/a.h", "functions": [], "lines": [{"line_number": 1, "count": 0}, {"line_number": 2, "count": 0}]}]}
`

// Files merge by path (a header in two translation units adds up); files outside the project or in the
// build folder are left out.
func TestAdd(t *testing.T) {
	c := Coverage{}
	if err := c.Add([]byte(gcovOutput), "/p", "/p/build"); err != nil {
		t.Fatal(err)
	}
	if len(c) != 2 || c["/p/src/a.c"] == nil || c["/p/src/a.h"] == nil {
		t.Fatalf("files: %v", c)
	}
	if covered, total := c["/p/src/a.c"].Covered(); covered != 1 || total != 4 {
		t.Errorf("a.c: %d of %d", covered, total)
	}
	if got := c["/p/src/a.c"].Uncovered(); len(got) != 3 || got[0] != 4 || got[2] != 9 {
		t.Errorf("uncovered: %v", got)
	}
	if h := c["/p/src/a.h"]; h.Lines[1] != 1 || h.Lines[2] != 0 {
		t.Errorf("a.h merged: %v", h.Lines)
	}
	if r := ranges([]int{4, 5, 9, 10, 11, 20}); len(r) != 3 || r[0] != [2]int{4, 5} || r[1] != [2]int{9, 11} {
		t.Errorf("ranges: %v", r)
	}
	// over lines without code (a "{", a blank line), never over one that ran
	code := map[int]int64{10: 0, 12: 0, 13: 3, 15: 0}
	if r := rangesIn([]int{10, 12, 15}, code); len(r) != 2 || r[0] != [2]int{10, 12} || r[1] != [2]int{15, 15} {
		t.Errorf("ranges over gaps: %v", r)
	}
}

func TestOpenLink(t *testing.T) {
	link := OpenLink("/home/me/my project/src/a b.c", 42)
	if strings.Contains(link, " ") || !strings.HasPrefix(link, "view:open/42/") {
		t.Fatalf("link: %s", link)
	}
	path, line, ok := ParseOpenLink(strings.TrimPrefix(link, "view:"))
	if !ok || path != "/home/me/my project/src/a b.c" || line != 42 {
		t.Errorf("parsed: %q %d %v", path, line, ok)
	}
	for _, bad := range []string{"open/x/%2Fa.c", "open/0/%2Fa.c", "open/3/relative.c", "copy/3", "open/3"} {
		if _, _, ok := ParseOpenLink(bad); ok {
			t.Errorf("%s parsed", bad)
		}
	}
}

func TestReport(t *testing.T) {
	c := Coverage{}
	c.Add([]byte(gcovOutput), "/p", "/p/build")
	summary := Summary(c, Run{"/p", "CMake, 2 tests passed"})
	for _, want := range []string{"Coverage of p", "CMake, 2 tests passed", "33.3%", "(2 of 6)", "files/0.html", "src/a.c:4–9",
		`href="view:open/4/%2Fp%2Fsrc%2Fa.c"`, "1 of 2 functions"} {
		if !strings.Contains(summary, want) {
			t.Errorf("summary lacks %q", want)
		}
	}
	if s := Summary(Coverage{}, Run{"/p", "Meson"}); !strings.Contains(s, "No coverage data") {
		t.Errorf("empty summary: %s", s)
	}
	page := FilePage(c["/p/src/a.c"], "/p", []string{"", "", "int f(void) <x>", "{", "  return 0;", "", "", "", "int g;"})
	for _, want := range []string{`<tr class="run"><td class="n">3</td><td class="c">2</td><td>int f(void) &lt;x&gt;</td>`,
		`<tr class="miss"><td class="n"><a href="view:open/4/%2Fp%2Fsrc%2Fa.c">4</a>`, `<tr class=""><td class="n">6</td>`,
		"../index.html"} {
		if !strings.Contains(page, want) {
			t.Errorf("file page lacks %q", want)
		}
	}
	plain := PlainReport(c, Run{"/p", "Meson"})
	if !strings.Contains(plain, "\n/p/src/a.c:4\n") || !strings.HasSuffix(plain, "/p/src/a.h:2") {
		t.Errorf("plain report: %s", plain)
	}
}

func TestTestOptions(t *testing.T) {
	root := t.TempDir()
	os.WriteFile(filepath.Join(root, "CMakeLists.txt"), []byte("project(x)\n"+
		"option(X_NATIVE \"native\" OFF)\noption(X_BUILD_TESTS \"tests\" OFF)\n  option( ENABLE_TESTING \"t\" OFF)\n"+
		"option(BUILD_TESTING \"ctest\" ON)\n# option(X_TESTS_OLD)\n"), 0o644)
	got := strings.Join(TestOptions(root), " ")
	if got != "-DBUILD_TESTING=ON -DX_BUILD_TESTS=ON -DENABLE_TESTING=ON" {
		t.Errorf("options: %s", got)
	}
}

// The build's compilers: never unbounded, fewer when memory is short.
func TestJobs(t *testing.T) {
	cases := [][3]int64{{16, 20 << 30, 16}, {16, 6<<30 + 1<<29, 6}, {16, 1 << 29, 1}, {4, 0, 4}}
	for _, c := range cases {
		if got := jobsFor(int(c[0]), c[1]); int64(got) != c[2] {
			t.Errorf("jobsFor(%d, %d) = %d, want %d", c[0], c[1], got, c[2])
		}
	}
	if n, err := strconv.Atoi(Jobs()); err != nil || n < 1 {
		t.Errorf("Jobs() = %q", Jobs())
	}
	for _, step := range Steps(CMake, "/p", "/b", true, Settings{}) {
		if step.Argv[1] == "--build" && step.Argv[len(step.Argv)-1] == "--parallel" {
			t.Error("cmake --build --parallel without a number")
		}
	}
}

func TestTestSummary(t *testing.T) {
	cases := map[string]string{
		"100% tests passed, 0 tests failed out of 3\n":                                   "3 tests passed",
		"67% tests passed, 1 tests failed out of 3\n":                                    "1 of 3 tests failed",
		"100% tests passed, 0 tests failed out of 1\n":                                   "1 test passed",
		"100% tests passed out of 2\n":                                                   "2 tests passed",
		"Ok:                 4   \nExpected Fail:      0   \nFail:               1   \n": "1 test failed, 4 passed",
		"Ok:                 2   \nExpected Fail:      0   \nFail:               0   \n": "2 tests passed",
		"No tests were found!!!\n":                                                       "no tests found",
		"something else":                                                                 "",
	}
	for output, want := range cases {
		if got := TestSummary(output); got != want {
			t.Errorf("%q: %q, want %q", output, got, want)
		}
	}
}

// The whole way on a real CMake project, when gcc, gcov and cmake are there.
func TestCMakeProject(t *testing.T) {
	for _, program := range []string{"cc", "gcov", "cmake", "ctest"} {
		if _, err := exec.LookPath(program); err != nil {
			t.Skip("no " + program)
		}
	}
	root := t.TempDir()
	write := func(name, text string) {
		os.MkdirAll(filepath.Dir(filepath.Join(root, name)), 0o755)
		if err := os.WriteFile(filepath.Join(root, name), []byte(text), 0o644); err != nil {
			t.Fatal(err)
		}
	}
	write("CMakeLists.txt", "cmake_minimum_required(VERSION 3.16)\nproject(demo C)\nenable_testing()\n"+
		"add_executable(t t.c)\nadd_test(NAME t COMMAND t)\n")
	write("t.c", "int half(int x)\n{\n  if (x < 0)\n    return 0;\n  return x / 2;\n}\n\nint main(void)\n{\n  return half(4) != 2;\n}\n")
	build := filepath.Join(t.TempDir(), "build")
	if Detect(root) != CMake {
		t.Fatal("not CMake")
	}
	how := ""
	for _, step := range Steps(CMake, root, build, true, Settings{}) {
		outcome := RunStep(step, root)
		if outcome.Failed {
			t.Fatalf("%s failed:\n%s", step.Say, outcome.Output)
		}
		if step.Test {
			how = TestSummary(outcome.Output)
		}
	}
	if how != "1 test passed" {
		t.Errorf("tests: %q", how)
	}
	c, err := Collect(DataFiles(build), root, build)
	if err != nil {
		t.Fatal(err)
	}
	f := c[tidy(filepath.Join(root, "t.c"))]
	if f == nil {
		t.Fatalf("no t.c in %v", c)
	}
	if got := f.Uncovered(); len(got) != 1 || got[0] != 4 {
		t.Errorf("uncovered: %v (lines %v)", got, f.Lines)
	}
	index, err := WriteReport(c, Run{root, "CMake, " + how}, filepath.Join(t.TempDir(), "report"))
	if err != nil {
		t.Fatal(err)
	}
	if _, err := os.Stat(filepath.Join(filepath.Dir(index), "files", "0.html")); err != nil {
		t.Error(err)
	}
}

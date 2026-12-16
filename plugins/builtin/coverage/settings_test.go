package main

import (
	"os"
	"path/filepath"
	"strings"
	"testing"
)

// A project without settings gets the defaults; saved ones come back per project, the others kept.
func TestSettingsFile(t *testing.T) {
	file := filepath.Join(t.TempDir(), "t-code-coverage", "settings.json")
	if s := LoadSettings(file, "/a"); strings.Join(s.Exclude, " ") != "tests test external third_party" {
		t.Fatalf("defaults: %v", s.Exclude)
	}
	if err := SaveSettings(file, "/a", Settings{Exclude: []string{}, Args: []string{"-DX=ON"}, Filter: "Unit"}); err != nil {
		t.Fatal(err)
	}
	SaveSettings(file, "/b", Settings{Exclude: []string{"gen"}})
	a := LoadSettings(file, "/a")
	if len(a.Exclude) != 0 || a.Args[0] != "-DX=ON" || a.Filter != "Unit" {
		t.Errorf("/a: %+v", a)
	}
	if b := LoadSettings(file, "/b"); b.Exclude[0] != "gen" {
		t.Errorf("/b: %+v", b)
	}
	if s := LoadSettings(file, "/c"); len(s.Exclude) != 4 {
		t.Errorf("/c: %+v", s)
	}
}

func TestSettingsApply(t *testing.T) {
	s := Settings{Exclude: []string{"tests"}}
	if note := s.Apply("exclude docs/ ./gen tests"); note != "" || strings.Join(s.Exclude, " ") != "tests docs gen" {
		t.Errorf("exclude: %q %v", note, s.Exclude)
	}
	for _, bad := range []string{"exclude /etc", "exclude ../x", "exclude .", "exclude", "frobnicate"} {
		if note := s.Apply(bad); note == "" {
			t.Errorf("%q taken", bad)
		}
	}
	s.Apply("include docs")
	s.Apply("args  -DA=1   -DB=2 ")
	s.Apply("filter  Unit|Parse ")
	if strings.Join(s.Exclude, " ") != "tests gen" || strings.Join(s.Args, " ") != "-DA=1 -DB=2" || s.Filter != "Unit|Parse" {
		t.Errorf("after: %+v", s)
	}
	s.Apply("args")
	s.Apply("filter")
	if len(s.Args) != 0 || s.Filter != "" {
		t.Errorf("cleared: %+v", s)
	}
}

func TestSettingsLinks(t *testing.T) {
	s := Settings{Exclude: []string{"tests", "external"}, Args: []string{"-DX=ON"}, Filter: "Unit"}
	page := SettingsPage("/p/demo", CMake, s, "a note")
	for _, want := range []string{"**demo** · CMake", "> a note", "`tests/` · [count it](view:include/0)",
		"(view:clear-args)", "`Unit` · [change](view:filter)", "(view:run)", "`-DBUILD_TESTING=ON`"} {
		if !strings.Contains(page, want) {
			t.Errorf("page lacks %q:\n%s", want, page)
		}
	}
	if p := SettingsPage("/p/demo", Meson, Settings{}, ""); !strings.Contains(p, "Meson options") ||
		strings.Contains(p, "clear-args") || !strings.Contains(p, "Nothing: every file") {
		t.Errorf("meson page:\n%s", p)
	}
	if fill, _ := SettingsLink("args", &s); fill != "args -DX=ON" {
		t.Errorf("args fill: %q", fill)
	}
	if fill, run := SettingsLink("run", &s); fill != "" || !run {
		t.Error("run")
	}
	SettingsLink("include/0", &s)
	SettingsLink("include/9", &s)
	SettingsLink("clear-filter", &s)
	if strings.Join(s.Exclude, " ") != "external" || s.Filter != "" {
		t.Errorf("after links: %+v", s)
	}
	SettingsLink("defaults", &s)
	if len(s.Exclude) != 4 {
		t.Errorf("defaults: %v", s.Exclude)
	}
}

// The settings reach the commands: the arguments the configure step, the filter the tests; folders
// left out only where the project has them.
func TestSettingsInSteps(t *testing.T) {
	s := Settings{Args: []string{"-DX=ON"}, Filter: "Unit"}
	steps := Steps(CMake, "/p", "/b", true, s)
	if a := steps[0].Argv; a[len(a)-1] != "-DX=ON" {
		t.Errorf("configure: %v", a)
	}
	if a := strings.Join(steps[2].Argv, " "); !strings.HasSuffix(a, "-R Unit") {
		t.Errorf("ctest: %s", a)
	}
	m := Steps(Meson, "/p", "/b", false, s)
	if a := strings.Join(m[0].Argv, " "); !strings.Contains(a, "--reconfigure -DX=ON") {
		t.Errorf("meson setup: %s", a)
	}
	if a := m[2].Argv; a[len(a)-1] != "Unit" {
		t.Errorf("meson test: %v", a)
	}
	root := filepath.ToSlash(t.TempDir()) // as t-code gives it, also on Windows
	os.Mkdir(filepath.Join(root, "tests"), 0o755)
	d := Settings{Exclude: DefaultExclude}
	if got := d.LeftOut(root); got != "tests/" {
		t.Errorf("left out: %q", got)
	}
	c := Coverage{}
	c.Add([]byte(`{"current_working_directory": "`+root+`", "files": [`+
		`{"file": "src/a.c", "functions": [], "lines": [{"line_number": 1, "count": 1}]},`+
		`{"file": "tests/t.c", "functions": [], "lines": [{"line_number": 1, "count": 1}]}]}`), root, d.Skip(root)...)
	if len(c) != 1 || c[root+"/src/a.c"] == nil {
		t.Errorf("collected: %v", c)
	}
}

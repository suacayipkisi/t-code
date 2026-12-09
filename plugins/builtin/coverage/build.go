package main

// Building with coverage: a CMake or Meson project is configured with --coverage in a build folder of
// the plugin's own (in t-code's cache, never in the project), built, and its tests run there.

import (
	"crypto/sha256"
	"encoding/hex"
	"fmt"
	"os"
	"os/exec"
	"path/filepath"
	"regexp"
	"runtime"
	"strconv"
	"strings"
)

// System is how a project builds.
type System int

const (
	None System = iota
	CMake
	Meson
)

func (s System) String() string {
	return [...]string{"its own build", "CMake", "Meson"}[s]
}

// Detect: CMake when the project has a CMakeLists.txt (and cmake is there), else Meson for meson.build.
func Detect(root string) System {
	has := func(name, program string) bool {
		_, err := os.Stat(filepath.Join(root, name))
		_, missing := exec.LookPath(program)
		return err == nil && missing == nil
	}
	switch {
	case has("CMakeLists.txt", "cmake"):
		return CMake
	case has("meson.build", "meson"):
		return Meson
	}
	return None
}

// Folder is the plugin's folder for a project: <cache>/t-code-coverage/projects/<name>-<hash>.
func Folder(root string) string {
	cache, err := os.UserCacheDir()
	if err != nil {
		cache = os.TempDir()
	}
	sum := sha256.Sum256([]byte(root))
	return filepath.Join(cache, "t-code-coverage", "projects", filepath.Base(root)+"-"+hex.EncodeToString(sum[:4]))
}

// Step is one program to run, with what to say while it runs.
type Step struct {
	Say  string
	Argv []string
	Test bool // its failure is the tests', not the build's: the report still comes
}

// Steps is how system builds root in build with coverage and runs its tests. reconfigure: the build
// folder is new (Meson sets up once; CMake configures each time, which is quick when nothing changed).
// Jobs is how many compilers the build runs at once: one per processor, and no more than the memory
// free now holds at 1 GiB each (a C++ compiler with coverage takes most of that). "--parallel" without
// a number lets make start one per source file: hundreds, until the machine runs out of memory.
func Jobs() string {
	return strconv.Itoa(jobsFor(runtime.NumCPU(), memAvailable()))
}

func jobsFor(processors int, available int64) int {
	jobs := processors
	if available > 0 && int(available>>30) < jobs {
		jobs = int(available >> 30)
	}
	return max(jobs, 1)
}

// memAvailable: /proc/meminfo's MemAvailable in bytes, 0 when it cannot be read.
func memAvailable() int64 {
	text, _ := os.ReadFile("/proc/meminfo")
	for _, line := range strings.Split(string(text), "\n") {
		if f := strings.Fields(line); len(f) >= 2 && f[0] == "MemAvailable:" {
			kb, _ := strconv.ParseInt(f[1], 10, 64)
			return kb << 10
		}
	}
	return 0
}

// testOption: an option() in a CMakeLists.txt that turns a project's tests on (FOO_BUILD_TESTS, ENABLE_TESTING).
var testOption = regexp.MustCompile(`(?im)^\s*option\s*\(\s*([A-Za-z0-9_]*TEST(?:S|ING))\b`)

// TestOptions turns the project's tests on, many projects build none by default: BUILD_TESTING (CTest's
// own) and each option of the top CMakeLists.txt named like a tests switch.
func TestOptions(root string) []string {
	out := []string{"-DBUILD_TESTING=ON"}
	text, _ := os.ReadFile(filepath.Join(root, "CMakeLists.txt"))
	for _, m := range testOption.FindAllStringSubmatch(string(text), -1) {
		if m[1] != "BUILD_TESTING" {
			out = append(out, "-D"+m[1]+"=ON")
		}
	}
	return out
}

// Steps are the build and test commands, with the project's own settings: arguments for the configure
// step and a filter for the tests.
func Steps(system System, root, build string, fresh bool, set Settings) []Step {
	switch system {
	case CMake:
		configure := append([]string{"cmake", "-S", root, "-B", build, "-DCMAKE_BUILD_TYPE=Debug",
			"-DCMAKE_C_FLAGS=--coverage", "-DCMAKE_CXX_FLAGS=--coverage",
			"-DCMAKE_EXE_LINKER_FLAGS=--coverage", "-DCMAKE_SHARED_LINKER_FLAGS=--coverage"}, TestOptions(root)...)
		test := []string{"ctest", "--test-dir", build, "--output-on-failure"}
		if set.Filter != "" {
			test = append(test, "-R", set.Filter)
		}
		return []Step{
			{"Configuring with CMake…", append(configure, set.Args...), false},
			{"Building…", []string{"cmake", "--build", build, "--parallel", Jobs()}, false},
			{"Running the tests…", test, true},
		}
	case Meson:
		setup := []string{"meson", "setup", build, root, "-Db_coverage=true", "--buildtype=debug"}
		if !fresh { // the arguments may have changed since
			setup = append(setup, "--reconfigure")
		}
		test := []string{"meson", "test", "-C", build, "--print-errorlogs"}
		if set.Filter != "" {
			test = append(test, set.Filter)
		}
		return []Step{
			{"Setting up with Meson…", append(setup, set.Args...), false},
			{"Building…", []string{"meson", "compile", "-C", build, "-j", Jobs()}, false},
			{"Running the tests…", test, true},
		}
	}
	return nil
}

// Outcome is what a step printed and whether it failed.
type Outcome struct {
	Output string
	Failed bool
}

// RunStep runs one step in root, its output together.
func RunStep(step Step, root string) Outcome {
	cmd := exec.Command(step.Argv[0], step.Argv[1:]...)
	cmd.Dir = root
	out, err := cmd.CombinedOutput()
	return Outcome{string(out), err != nil}
}

var ctestSummary = regexp.MustCompile(`(\d+)% tests passed, (\d+) tests? failed out of (\d+)`)
var mesonSummary = regexp.MustCompile(`(?m)^Ok:\s+(\d+)\s*$[\s\S]*?^Fail:\s+(\d+)\s*$`)

// TestSummary is what a test run's output says about it ("3 tests passed", "1 of 4 tests failed"), or "".
func TestSummary(output string) string {
	if m := ctestSummary.FindStringSubmatch(output); m != nil {
		if m[2] == "0" {
			return plural(m[3], "test") + " passed"
		}
		return fmt.Sprintf("%s of %s failed", m[2], plural(m[3], "test"))
	}
	if m := mesonSummary.FindStringSubmatch(output); m != nil {
		if m[2] == "0" {
			return plural(m[1], "test") + " passed"
		}
		return fmt.Sprintf("%s failed, %s passed", plural(m[2], "test"), m[1])
	}
	if strings.Contains(output, "No tests were found") {
		return "no tests found"
	}
	return ""
}

func plural(n, word string) string {
	if n == "1" {
		return "1 " + word
	}
	return n + " " + word + "s"
}

// Tail is the last lines of output.
func Tail(output string, lines int) string {
	all := strings.Split(strings.TrimRight(output, "\n"), "\n")
	if len(all) > lines {
		all = all[len(all)-lines:]
	}
	return strings.Join(all, "\n")
}

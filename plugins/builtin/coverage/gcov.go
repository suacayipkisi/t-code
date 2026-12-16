package main

// Reading coverage: gcov's own JSON (gcov --json-format --stdout, GCC 9 and newer), one document per
// line for each .gcda file, merged by source file (a header counted in several translation units adds up).

import (
	"bufio"
	"bytes"
	"encoding/json"
	"io/fs"
	"os"
	"os/exec"
	"path/filepath"
	"sort"
	"strings"
)

// Function is a function's place and whether a test ran it.
type Function struct {
	Name  string
	Line  int
	Count int64
}

// File is one source file's coverage: each line that holds code and how often it ran.
type File struct {
	Path      string // absolute
	Lines     map[int]int64
	Functions map[string]*Function // by name
}

// Covered and Total count its lines that hold code.
func (f *File) Covered() (covered, total int) {
	for _, count := range f.Lines {
		total++
		if count > 0 {
			covered++
		}
	}
	return covered, total
}

// Uncovered is its lines that hold code and never ran, in order.
func (f *File) Uncovered() []int {
	var lines []int
	for line, count := range f.Lines {
		if count == 0 {
			lines = append(lines, line)
		}
	}
	sort.Ints(lines)
	return lines
}

type gcovDocument struct {
	Cwd   string `json:"current_working_directory"`
	Files []struct {
		File      string `json:"file"`
		Functions []struct {
			Name      string `json:"demangled_name"`
			StartLine int    `json:"start_line"`
			Count     int64  `json:"execution_count"`
		} `json:"functions"`
		Lines []struct {
			Number int   `json:"line_number"`
			Count  int64 `json:"count"`
		} `json:"lines"`
	} `json:"files"`
}

// Coverage is the merged coverage of a project's files.
type Coverage map[string]*File

// Add merges gcov's JSON output (one document per line) into c, keeping only files under root and not
// under any of skip (the build folder): system and generated headers are left out.
func (c Coverage) Add(output []byte, root string, skip ...string) error {
	scanner := bufio.NewScanner(bytes.NewReader(output))
	scanner.Buffer(make([]byte, 1<<20), 1<<30)
	for scanner.Scan() {
		line := bytes.TrimSpace(scanner.Bytes())
		if len(line) == 0 {
			continue
		}
		var doc gcovDocument
		if err := json.Unmarshal(line, &doc); err != nil {
			return err
		}
		for _, f := range doc.Files {
			path := f.File
			if !isAbs(path) {
				path = filepath.Join(doc.Cwd, path)
			}
			path = tidy(path)
			if !inside(path, root) || insideAny(path, skip) {
				continue
			}
			file := c[path]
			if file == nil {
				file = &File{Path: path, Lines: map[int]int64{}, Functions: map[string]*Function{}}
				c[path] = file
			}
			for _, l := range f.Lines {
				file.Lines[l.Number] += l.Count
			}
			for _, fn := range f.Functions {
				if old := file.Functions[fn.Name]; old != nil {
					old.Count += fn.Count
				} else {
					file.Functions[fn.Name] = &Function{fn.Name, fn.StartLine, fn.Count}
				}
			}
		}
	}
	return scanner.Err()
}

// Sorted is the files by path.
func (c Coverage) Sorted() []*File {
	files := make([]*File, 0, len(c))
	for _, f := range c {
		files = append(files, f)
	}
	sort.Slice(files, func(i, j int) bool { return files[i].Path < files[j].Path })
	return files
}

// isAbs: an absolute path, also "/like/this" on Windows (a path on the current drive).
func isAbs(path string) bool {
	return filepath.IsAbs(path) || strings.HasPrefix(filepath.ToSlash(path), "/")
}

// tidy is filepath.Clean with '/': t-code writes paths so on Windows too (C:/like/this).
func tidy(path string) string {
	return filepath.ToSlash(filepath.Clean(path))
}

func inside(path, dir string) bool {
	rel, err := filepath.Rel(dir, path)
	return err == nil && rel != ".." && !strings.HasPrefix(rel, ".."+string(filepath.Separator))
}

func insideAny(path string, dirs []string) bool {
	for _, d := range dirs {
		if d != "" && inside(path, d) {
			return true
		}
	}
	return false
}

// DataFiles is the .gcda files under dir (not in .git or hidden folders).
func DataFiles(dir string) []string {
	var found []string
	filepath.WalkDir(dir, func(path string, d fs.DirEntry, err error) error {
		if err != nil {
			return nil
		}
		if d.IsDir() && path != dir && strings.HasPrefix(d.Name(), ".") {
			return filepath.SkipDir
		}
		if !d.IsDir() && strings.HasSuffix(d.Name(), ".gcda") {
			found = append(found, path)
		}
		return nil
	})
	sort.Strings(found)
	return found
}

// Collect runs gcov over the data files (a batch at a time) and merges what it says.
func Collect(data []string, root string, skip ...string) (Coverage, error) {
	c := Coverage{}
	const batch = 200
	for start := 0; start < len(data); start += batch {
		end := min(start+batch, len(data))
		cmd := exec.Command("gcov", append([]string{"--json-format", "--stdout"}, data[start:end]...)...)
		cmd.Dir = filepath.Dir(data[start])
		cmd.Stderr = nil
		out, err := cmd.Output()
		if err != nil && len(out) == 0 {
			return nil, err
		}
		if err := c.Add(out, root, skip...); err != nil {
			return nil, err
		}
	}
	return c, nil
}

// RemoveData deletes the .gcda files under dir: the next test run counts from zero.
func RemoveData(dir string) {
	for _, f := range DataFiles(dir) {
		os.Remove(f)
	}
}

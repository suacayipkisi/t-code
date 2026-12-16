package main

// The report: index.html (the totals, each file with its share of lines run, the lines no test ran)
// and a page per file (its source, each line marked). Lines link back to t-code as view:open/<line>/<path>
// (the plugin opens the file there); nothing loads from the network.

import (
	"bufio"
	"fmt"
	"html"
	"net/url"
	"os"
	"path/filepath"
	"strconv"
	"strings"
)

const mostUncovered = 300 // lines listed under "Not run" on the summary

const style = `<style>
:root { color-scheme: light dark; --bg: #ffffff; --fg: #1f2328; --dim: #656d76; --line: #d0d7de;
  --run: #dafbe1; --run-fg: #116329; --miss: #ffebe9; --miss-fg: #a40e26; --bar: #e8eaed; }
@media (prefers-color-scheme: dark) { :root { --bg: #1e1e1e; --fg: #d4d4d4; --dim: #8b949e; --line: #3c3c3c;
  --run: #10301a; --run-fg: #7ee787; --miss: #3d1418; --miss-fg: #ff7b72; --bar: #2d2d2d; } }
body { background: var(--bg); color: var(--fg); font: 14px system-ui, sans-serif; margin: 20px 28px; }
h1 { font-size: 20px; margin: 0 0 4px; } h2 { font-size: 16px; margin: 24px 0 8px; }
.dim { color: var(--dim); } a { color: inherit; }
table { border-collapse: collapse; } td, th { padding: 3px 10px; text-align: left; border-bottom: 1px solid var(--line); }
td.num, th.num { text-align: right; font-variant-numeric: tabular-nums; }
table.files { max-width: 100%; } table.files td:first-child { overflow-wrap: anywhere; }
.bar { width: 120px; height: 8px; background: var(--bar); border-radius: 4px; overflow: hidden; }
.bar > div { height: 100%; background: var(--run-fg); }
.big { font-size: 28px; font-weight: 600; }
ul.miss { columns: 2; padding-left: 18px; } ul.miss a { color: var(--miss-fg); }
pre { font: 13px ui-monospace, monospace; margin: 0; }
table.src { width: 100%; } .src td { border: 0; padding: 0 8px; white-space: pre; font: 13px ui-monospace, monospace; }
.src td:last-child { width: 100%; }
.src td.n, .src td.c { color: var(--dim); text-align: right; user-select: none; }
.src tr.run { background: var(--run); } .src tr.miss { background: var(--miss); }
.src tr.miss td.n a { color: var(--miss-fg); font-weight: 600; }
</style>`

// Run says what the report is of.
type Run struct {
	Project string // the project's folder
	How     string // "CMake, 3 tests passed", ...
}

func percent(covered, total int) float64 {
	if total == 0 {
		return 100
	}
	return 100 * float64(covered) / float64(total)
}

// OpenLink is the view: link that opens path at line in t-code.
func OpenLink(path string, line int) string {
	return "view:open/" + strconv.Itoa(line) + "/" + url.PathEscape(path)
}

// ParseOpenLink reads what OpenLink made (without "view:").
func ParseOpenLink(link string) (path string, line int, ok bool) {
	rest, found := strings.CutPrefix(link, "open/")
	if !found {
		return "", 0, false
	}
	number, escaped, found := strings.Cut(rest, "/")
	line, err := strconv.Atoi(number)
	if !found || err != nil || line < 1 {
		return "", 0, false
	}
	path, err = url.PathUnescape(escaped)
	if err != nil || !isAbs(path) {
		return "", 0, false
	}
	return path, line, true
}

// ranges folds sorted line numbers into runs ("6", "10–12").
func ranges(lines []int) [][2]int {
	return rangesIn(lines, nil)
}

// rangesIn folds the lines no test ran into runs, joined over lines that hold no code (a lone "{", a
// blank line): only a line that ran ends a run. code: each line holding code (nil: every line does).
func rangesIn(lines []int, code map[int]int64) [][2]int {
	var out [][2]int
	for _, l := range lines {
		if n := len(out); n > 0 && onlyGaps(out[n-1][1], l, code) {
			out[n-1][1] = l
		} else {
			out = append(out, [2]int{l, l})
		}
	}
	return out
}

// onlyGaps: no line between from and to (both left out) holds code.
func onlyGaps(from, to int, code map[int]int64) bool {
	if code == nil {
		return to == from+1
	}
	for k := from + 1; k < to; k++ {
		if _, holds := code[k]; holds {
			return false
		}
	}
	return true
}

func rel(root, path string) string {
	if r, err := filepath.Rel(root, path); err == nil {
		return filepath.ToSlash(r)
	}
	return path
}

// Summary is index.html.
func Summary(c Coverage, run Run) string {
	var b strings.Builder
	files := c.Sorted()
	covered, total, fnRun, fnTotal := 0, 0, 0, 0
	for _, f := range files {
		cv, t := f.Covered()
		covered += cv
		total += t
		for _, fn := range f.Functions {
			fnTotal++
			if fn.Count > 0 {
				fnRun++
			}
		}
	}
	name := filepath.Base(run.Project)
	fmt.Fprintf(&b, "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>Coverage: %s</title>%s</head><body>",
		html.EscapeString(name), style)
	fmt.Fprintf(&b, "<h1>Coverage of %s</h1><p class=\"dim\">%s</p>", html.EscapeString(name), html.EscapeString(run.How))
	if len(files) == 0 {
		b.WriteString("<p>No coverage data: no test ran code built with <code>--coverage</code>.</p></body></html>")
		return b.String()
	}
	fmt.Fprintf(&b, "<p><span class=\"big\">%.1f%%</span> <span class=\"dim\">of lines (%d of %d), %d of %d functions</span></p>",
		percent(covered, total), covered, total, fnRun, fnTotal)

	b.WriteString("<h2>Files</h2><table class=\"files\"><tr><th>File</th><th class=\"num\">Lines</th><th></th><th class=\"num\">Not run</th></tr>")
	for i, f := range files {
		cv, t := f.Covered()
		p := percent(cv, t)
		fmt.Fprintf(&b, "<tr><td><a href=\"files/%d.html\">%s</a></td><td class=\"num\">%.0f%%</td>"+
			"<td><div class=\"bar\"><div style=\"width:%.0f%%\"></div></div></td><td class=\"num\">%d</td></tr>",
			i, html.EscapeString(rel(run.Project, f.Path)), p, p, t-cv)
	}
	b.WriteString("</table>")

	b.WriteString("<h2>Not run</h2><ul class=\"miss\">")
	listed := 0
	for _, f := range files {
		for _, r := range rangesIn(f.Uncovered(), f.Lines) {
			if listed == mostUncovered {
				break
			}
			where := fmt.Sprintf("%s:%d", rel(run.Project, f.Path), r[0])
			if r[1] > r[0] {
				where += fmt.Sprintf("–%d", r[1])
			}
			fmt.Fprintf(&b, "<li><a href=\"%s\">%s</a></li>", html.EscapeString(OpenLink(f.Path, r[0])),
				html.EscapeString(where))
			listed++
		}
	}
	if listed == 0 {
		b.WriteString("<li class=\"dim\">Every line ran.</li>")
	}
	b.WriteString("</ul>")
	if listed == mostUncovered {
		b.WriteString("<p class=\"dim\">More in each file's page.</p>")
	}
	b.WriteString("</body></html>")
	return b.String()
}

// FilePage is a file's source with its lines marked; source is its text (nil when it cannot be read).
func FilePage(f *File, root string, source []string) string {
	var b strings.Builder
	cv, t := f.Covered()
	name := rel(root, f.Path)
	fmt.Fprintf(&b, "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>%s</title>%s</head><body>",
		html.EscapeString(name), style)
	fmt.Fprintf(&b, "<p><a href=\"../index.html\">← All files</a></p><h1>%s</h1>"+
		"<p class=\"dim\">%.1f%% of lines (%d of %d). A red line number opens the file there.</p>",
		html.EscapeString(name), percent(cv, t), cv, t)
	if source == nil {
		b.WriteString("<p>The file cannot be read any more.</p></body></html>")
		return b.String()
	}
	b.WriteString("<table class=\"src\">")
	for i, text := range source {
		line := i + 1
		count, code := f.Lines[line]
		class, shown, number := "", "", strconv.Itoa(line)
		if code && count > 0 {
			class, shown = "run", strconv.FormatInt(count, 10)
		} else if code {
			class, shown = "miss", "0"
			number = fmt.Sprintf("<a href=\"%s\">%d</a>", html.EscapeString(OpenLink(f.Path, line)), line)
		}
		fmt.Fprintf(&b, "<tr class=\"%s\"><td class=\"n\">%s</td><td class=\"c\">%s</td><td>%s</td></tr>", class, number,
			shown, html.EscapeString(strings.ReplaceAll(text, "\t", "    ")))
	}
	b.WriteString("</table></body></html>")
	return b.String()
}

func readLines(path string) []string {
	file, err := os.Open(path)
	if err != nil {
		return nil
	}
	defer file.Close()
	var lines []string
	scanner := bufio.NewScanner(file)
	scanner.Buffer(make([]byte, 1<<20), 1<<24)
	for scanner.Scan() {
		lines = append(lines, scanner.Text())
	}
	return lines
}

// WriteReport writes index.html and files/<n>.html into dir (emptied first) and returns index.html's path.
func WriteReport(c Coverage, run Run, dir string) (string, error) {
	os.RemoveAll(dir)
	if err := os.MkdirAll(filepath.Join(dir, "files"), 0o755); err != nil {
		return "", err
	}
	for i, f := range c.Sorted() {
		page := FilePage(f, run.Project, readLines(f.Path))
		if err := os.WriteFile(filepath.Join(dir, "files", strconv.Itoa(i)+".html"), []byte(page), 0o644); err != nil {
			return "", err
		}
	}
	index := filepath.Join(dir, "index.html")
	return index, os.WriteFile(index, []byte(Summary(c, run)), 0o644)
}

// PlainReport is the report as text lines, for a t-code without web views: the totals, then each line not
// run as path:line (Enter or a double click on one opens it).
func PlainReport(c Coverage, run Run) string {
	var b strings.Builder
	covered, total := 0, 0
	for _, f := range c.Sorted() {
		cv, t := f.Covered()
		covered += cv
		total += t
	}
	fmt.Fprintf(&b, "Coverage of %s: %.1f%% of lines (%d of %d). %s\n\nNot run:\n", filepath.Base(run.Project),
		percent(covered, total), covered, total, run.How)
	for _, f := range c.Sorted() {
		for _, r := range rangesIn(f.Uncovered(), f.Lines) {
			fmt.Fprintf(&b, "%s:%d\n", f.Path, r[0])
		}
	}
	return strings.TrimSuffix(b.String(), "\n")
}

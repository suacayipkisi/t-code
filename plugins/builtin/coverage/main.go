// Coverage for t-code, in Go (the standard library only).
//
//	run     builds the project with --coverage (CMake or Meson) in the plugin's own folder, runs its
//	        tests and shows the report in a web view tab (tapi_1_3)
//	report  shows the report of the .gcda files a test run left (a project that builds itself with
//	        --coverage, such as a Makefile one)
//	settings  the project's settings in a view of the right dock (settings.go)
//
// The report's lines link back as view:open/<line>/<path>: after showing it the program stays, listening
// for those links, until the tab closes, another project opens or a new report replaces it. A t-code
// without web views gets the report as text (Enter on a line opens it).
package main

import (
	"errors"
	"fmt"
	"html"
	"os"
	"path/filepath"
	"strconv"
	"strings"
	"syscall"
)

const viewID = "report"

// Report is the tab: a web view when t-code has them, else a text view.
type Report struct {
	t   *Tcode
	web bool
}

func page(title, body string) string {
	return "<!DOCTYPE html><html><head><meta charset=\"utf-8\">" + style + "</head><body><h1>" +
		html.EscapeString(title) + "</h1>" + body + "</body></html>"
}

// Open opens (or takes over) the report tab with a first message.
func Open(t *Tcode, message string) (*Report, error) {
	r := &Report{t: t, web: true}
	_, err := t.JSON("view-open", map[string]any{"id": viewID, "title": "Coverage", "where": "editor", "web": true,
		"text": page("Coverage", "<p>"+html.EscapeString(message)+"</p>")})
	var refused *TcodeError
	if errors.As(err, &refused) && (refused.Code == "no-web" || refused.Code == "too-many" ||
		refused.Code == "bad-argument") { // no web views here (or the tab is a text one from before)
		r.web = false
		_, err = t.JSON("view-open", map[string]any{"id": viewID, "title": "Coverage", "where": "editor",
			"text": message})
	}
	return r, err
}

// Say replaces the tab's page with a message (and output under it, when there is some).
func (r *Report) Say(message, output string) {
	if !r.web {
		r.t.Request("view-set", viewID+" "+strings.TrimSpace(message+"\n\n"+output))
		return
	}
	body := "<p>" + html.EscapeString(message) + "</p>"
	if output != "" {
		body += "<pre>" + html.EscapeString(output) + "</pre>"
	}
	r.t.Request("view-set", viewID+" "+page("Coverage", body))
}

// Show puts the finished report in the tab.
func (r *Report) Show(c Coverage, run Run, folder string) error {
	if !r.web {
		_, err := r.t.Request("view-set", viewID+" "+PlainReport(c, run))
		return err
	}
	index, err := WriteReport(c, run, filepath.Join(folder, "report"))
	if err != nil {
		return err
	}
	_, err = r.t.JSON("view-open", map[string]any{"id": viewID, "title": "Coverage", "where": "editor", "web": true,
		"file": index})
	return err
}

func project(t *Tcode) string {
	if root := os.Getenv("TCODE_PROJECT_ROOT"); root != "" {
		return root
	}
	root, _ := t.Request("get-project", "")
	return root
}

// The listener -------------------------------------------------------------------------------------

// replaceListener ends the listener of the same view an earlier run left (its pid in the project's
// folder, in name; only when that process is still this plugin's program) and records this one.
func replaceListener(folder, name string) {
	pidfile := filepath.Join(folder, name)
	if data, err := os.ReadFile(pidfile); err == nil {
		if pid, err := strconv.Atoi(strings.TrimSpace(string(data))); err == nil && pid != os.Getpid() {
			if cmdline, err := os.ReadFile(fmt.Sprintf("/proc/%d/cmdline", pid)); err == nil &&
				strings.Contains(string(cmdline), "/coverage-") {
				if p, err := os.FindProcess(pid); err == nil {
					p.Signal(syscall.SIGTERM)
				}
			}
		}
	}
	os.MkdirAll(folder, 0o755)
	os.WriteFile(pidfile, []byte(strconv.Itoa(os.Getpid())), 0o644)
}

// listen opens the files the report's links name until the tab closes or another project opens.
func listen(requests *Tcode) error {
	events, err := Connect()
	if err != nil {
		return err
	}
	defer events.Close()
	return ViewEvents(events, func(e ViewEvent) bool {
		switch {
		case e.Event == "project_changed":
			return false
		case e.Plugin != os.Getenv("TCODE_PLUGIN_ID") || e.ID != viewID:
		case e.Event == "view_closed":
			return false
		case e.Event == "view_link":
			if path, line, ok := ParseOpenLink(e.Link); ok {
				requests.Request("open", fmt.Sprintf("%s:%d", path, line))
			}
		case e.Event == "view_activated": // the text report: a line "path:line"
			if i := strings.LastIndexByte(e.Text, ':'); i > 0 && filepath.IsAbs(e.Text) {
				requests.Request("open", e.Text[:i]+":"+e.Text[i+1:])
			}
		}
		return true
	})
}

// Commands -----------------------------------------------------------------------------------------

func runTests(t *Tcode) error {
	root := project(t)
	folder := Folder(root)
	replaceListener(folder, "listener.pid")
	system := Detect(root)
	if system == None {
		t.Say("Coverage: no CMakeLists.txt or meson.build here; build with --coverage, run the tests, then Show Report")
		return showReport(t, root, folder, "")
	}
	set := LoadSettings(settingsFile(), root)
	report, err := Open(t, "Starting…")
	if err != nil {
		return err
	}
	build := filepath.Join(folder, "build")
	_, statErr := os.Stat(build)
	how := system.String()
	for _, step := range Steps(system, root, build, statErr != nil, set) {
		report.Say(step.Say, "")
		if step.Test {
			RemoveData(build) // count this run only
		}
		outcome := RunStep(step, root)
		if step.Test {
			if summary := TestSummary(outcome.Output); summary != "" {
				how += ", " + summary
			} else if outcome.Failed {
				how += ", the tests failed"
			}
		} else if outcome.Failed {
			report.Say(step.Say+" failed:", Tail(outcome.Output, 40))
			t.Say("Coverage: the build failed")
			return nil
		}
	}
	c, err := Collect(DataFiles(build), root, append(set.Skip(root), build)...)
	if err != nil {
		report.Say("gcov could not read the coverage data:", err.Error())
		return nil
	}
	if left := set.LeftOut(root); left != "" {
		how += "; left out: " + left
	}
	if err := report.Show(c, Run{root, how}, folder); err != nil {
		return err
	}
	return listen(t)
}

// showReport: the .gcda files under root (a build of the project's own), else in the plugin's build folder.
func showReport(t *Tcode, root, folder, how string) error {
	data, skip := DataFiles(root), ""
	if len(data) == 0 {
		skip = filepath.Join(folder, "build")
		data = DataFiles(skip)
	}
	report, err := Open(t, "Reading the coverage data…")
	if err != nil {
		return err
	}
	if len(data) == 0 {
		report.Say("No coverage data in this project. Build it with --coverage (CFLAGS, CXXFLAGS and LDFLAGS), "+
			"run its tests, then Coverage: Show Report again; a CMake or Meson project can use Run Tests with Coverage.", "")
		return listen(t)
	}
	if how == "" {
		how = fmt.Sprintf("from %d .gcda files left by the last test run", len(data))
	}
	set := LoadSettings(settingsFile(), root)
	if left := set.LeftOut(root); left != "" {
		how += "; left out: " + left
	}
	c, err := Collect(data, root, append(set.Skip(root), skip, filepath.Join(root, "build"), filepath.Join(root, "_deps"))...)
	if err != nil {
		report.Say("gcov could not read the coverage data:", err.Error())
		return nil
	}
	if err := report.Show(c, Run{root, how}, folder); err != nil {
		return err
	}
	return listen(t)
}

func main() {
	command := ""
	if len(os.Args) > 1 {
		command = os.Args[1]
	}
	t, err := Connect()
	if err == nil {
		defer t.Close()
		switch command {
		case "run":
			err = runTests(t)
		case "report":
			root := project(t)
			replaceListener(Folder(root), "listener.pid")
			err = showReport(t, root, Folder(root), "")
		case "settings":
			err = showSettings(t)
		default:
			err = fmt.Errorf("unknown command %q", command)
		}
	}
	var closed *TcodeError
	if err != nil && !(errors.As(err, &closed) && closed.Code == "closed") {
		fmt.Fprintf(os.Stderr, "coverage: %s: %v\n", command, err)
		os.Exit(1)
	}
}

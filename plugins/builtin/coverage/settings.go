package main

// A project's settings, kept in ~/.config/t-code-coverage/settings.json (never in the project), and the
// Settings view: a Markdown view in the right dock, opened only by Coverage: Settings. Its links change a
// setting at once; the box under it takes the values ("exclude docs/", "args -DFOO=ON", "filter Unit").

import (
	"encoding/json"
	"fmt"
	"os"
	"os/exec"
	"path/filepath"
	"strconv"
	"strings"
)

const settingsID = "settings"

// DefaultExclude: folders left out of a project's report until its settings say otherwise: the tests
// themselves (always run, they would only lift the share) and code bundled from elsewhere.
var DefaultExclude = []string{"tests", "test", "external", "third_party"}

// Settings are one project's.
type Settings struct {
	Exclude []string `json:"exclude"` // folders of the project left out of the report
	Args    []string `json:"args"`    // more arguments for cmake's configure step or meson setup
	Filter  string   `json:"filter"`  // ctest -R's pattern, or meson test's test names
}

func settingsFile() string {
	dir, err := os.UserConfigDir()
	if err != nil {
		dir = filepath.Join(os.Getenv("HOME"), ".config")
	}
	return filepath.Join(dir, "t-code-coverage", "settings.json")
}

func loadAll(file string) map[string]Settings {
	all := map[string]Settings{}
	if data, err := os.ReadFile(file); err == nil {
		json.Unmarshal(data, &all)
	}
	return all
}

// LoadSettings: the project's settings, the defaults when it has none yet.
func LoadSettings(file, root string) Settings {
	if s, ok := loadAll(file)[root]; ok {
		return s
	}
	return Settings{Exclude: append([]string(nil), DefaultExclude...)}
}

// SaveSettings keeps the project's settings beside the other projects'.
func SaveSettings(file, root string, s Settings) error {
	all := loadAll(file)
	all[root] = s
	data, err := json.MarshalIndent(all, "", "  ")
	if err != nil {
		return err
	}
	if err := os.MkdirAll(filepath.Dir(file), 0o755); err != nil {
		return err
	}
	tmp := file + ".tmp"
	if err := os.WriteFile(tmp, append(data, '\n'), 0o644); err != nil {
		return err
	}
	return os.Rename(tmp, file)
}

// Skip: the excluded folders as full paths, for Collect.
func (s Settings) Skip(root string) []string {
	var out []string
	for _, folder := range s.Exclude {
		out = append(out, tidy(filepath.Join(root, folder)))
	}
	return out
}

// LeftOut: the excluded folders the project has, for the report's first line ("tests/, external/").
func (s Settings) LeftOut(root string) string {
	var out []string
	for _, folder := range s.Exclude {
		if info, err := os.Stat(filepath.Join(root, folder)); err == nil && info.IsDir() {
			out = append(out, folder+"/")
		}
	}
	return strings.Join(out, ", ")
}

// cleanFolder: a folder of the project as the settings keep it ("src/gen"), "" for one outside it.
func cleanFolder(folder string) string {
	folder = filepath.ToSlash(filepath.Clean(strings.TrimSpace(folder)))
	if folder == "." || isAbs(folder) || folder == ".." || strings.HasPrefix(folder, "../") {
		return ""
	}
	return folder
}

// Apply changes the settings by one line typed in the box; the answer says what it did, or what is wrong.
func (s *Settings) Apply(input string) string {
	word, rest, _ := strings.Cut(strings.TrimSpace(input), " ")
	rest = strings.TrimSpace(rest)
	switch word {
	case "exclude":
		added := 0
		for _, f := range strings.Fields(rest) {
			if f = cleanFolder(f); f == "" {
				return "Only folders inside the project can be left out."
			}
			if !contains(s.Exclude, f) {
				s.Exclude = append(s.Exclude, f)
				added++
			}
		}
		if added == 0 {
			return "Type the folders after exclude, such as: exclude docs/ generated/"
		}
	case "include":
		for _, f := range strings.Fields(rest) {
			s.Exclude = without(s.Exclude, cleanFolder(f))
		}
	case "args":
		s.Args = strings.Fields(rest)
	case "filter":
		s.Filter = rest
	default:
		return "Type exclude <folders>, include <folders>, args <arguments> or filter <pattern>."
	}
	return ""
}

func contains(list []string, s string) bool {
	for _, x := range list {
		if x == s {
			return true
		}
	}
	return false
}

func without(list []string, s string) []string {
	var out []string
	for _, x := range list {
		if x != s {
			out = append(out, x)
		}
	}
	return out
}

// SettingsPage is the view's Markdown: each setting with links that change it.
func SettingsPage(root string, system System, s Settings, note string) string {
	var b strings.Builder
	fmt.Fprintf(&b, "## Coverage settings\n\n**%s**", filepath.Base(root))
	if system != None {
		fmt.Fprintf(&b, " · %s", system)
	}
	b.WriteString("\n\n")
	if note != "" {
		fmt.Fprintf(&b, "> %s\n\n", note)
	}

	b.WriteString("### Left out of the report\n\n")
	if len(s.Exclude) == 0 {
		b.WriteString("Nothing: every file of the project counts.\n\n")
	}
	for i, folder := range s.Exclude {
		fmt.Fprintf(&b, "- `%s/` · [count it](view:include/%d)\n", folder, i)
	}
	if len(s.Exclude) > 0 {
		b.WriteString("\n")
	}
	b.WriteString("[Leave out a folder](view:exclude) · [Back to the defaults](view:defaults)\n\n")

	configure, tests := "CMake arguments", "Tests to run (ctest -R)"
	if system == Meson {
		configure, tests = "Meson options", "Tests to run (meson test)"
	}
	fmt.Fprintf(&b, "### More %s\n\n", configure)
	if len(s.Args) == 0 {
		b.WriteString("None.")
	} else {
		fmt.Fprintf(&b, "`%s`", strings.Join(s.Args, " "))
	}
	b.WriteString(" · [change](view:args)")
	if len(s.Args) > 0 {
		b.WriteString(" · [clear](view:clear-args)")
	}
	b.WriteString("\n\n")
	if system == CMake {
		fmt.Fprintf(&b, "Switched on by the plugin: `%s`\n\n", strings.Join(TestOptions(root), "` `"))
	}

	fmt.Fprintf(&b, "### %s\n\n", tests)
	if s.Filter == "" {
		b.WriteString("All of them.")
	} else {
		fmt.Fprintf(&b, "`%s`", s.Filter)
	}
	b.WriteString(" · [change](view:filter)")
	if s.Filter != "" {
		b.WriteString(" · [clear](view:clear-filter)")
	}
	b.WriteString("\n\n---\n\n[Run Tests with Coverage](view:run)\n\n")
	b.WriteString("In the box below: `exclude <folders>`, `include <folders>`, `args <arguments>`, `filter <pattern>`.\n")
	return b.String()
}

// SettingsLink acts on a link of the page: it changes s, or names what to put in the box
// (fill: "args -DFOO=ON"), or says to run.
func SettingsLink(link string, s *Settings) (fill string, run bool) {
	what, arg, _ := strings.Cut(link, "/")
	switch what {
	case "include":
		if i, err := strconv.Atoi(arg); err == nil && i >= 0 && i < len(s.Exclude) {
			s.Exclude = append(s.Exclude[:i:i], s.Exclude[i+1:]...)
		}
	case "exclude":
		return "exclude", false
	case "defaults":
		s.Exclude = append([]string(nil), DefaultExclude...)
	case "args":
		return strings.TrimSpace("args " + strings.Join(s.Args, " ")), false
	case "clear-args":
		s.Args = nil
	case "filter":
		return strings.TrimSpace("filter " + s.Filter), false
	case "clear-filter":
		s.Filter = ""
	case "run":
		return "", true
	}
	return "", false
}

// showSettings opens the Settings view in the right dock and keeps it in step until it closes or
// another project opens.
func showSettings(t *Tcode) error {
	root := project(t)
	system := Detect(root)
	file := settingsFile()
	draw := func(note string) error {
		_, err := t.Request("view-set", settingsID+" "+SettingsPage(root, system, LoadSettings(file, root), note))
		return err
	}
	if _, err := t.JSON("view-open", map[string]any{"id": settingsID, "title": "Coverage", "where": "right",
		"icon": "emblem-system-symbolic", "markdown": true, "input": "exclude docs/ · args -DFOO=ON · filter Unit",
		"text": SettingsPage(root, system, LoadSettings(file, root), "")}); err != nil {
		return err
	}
	replaceListener(Folder(root), "settings.pid")

	events, err := Connect()
	if err != nil {
		return err
	}
	defer events.Close()
	return ViewEvents(events, func(e ViewEvent) bool {
		if e.Event == "project_changed" {
			t.Request("view-close", settingsID) // its settings are another project's
			return false
		}
		if e.Plugin != os.Getenv("TCODE_PLUGIN_ID") || e.ID != settingsID {
			return true
		}
		s := LoadSettings(file, root)
		note := ""
		switch e.Event {
		case "view_closed":
			return false
		case "view_input":
			note = s.Apply(e.Text)
		case "view_link":
			fill, run := SettingsLink(e.Link, &s)
			if fill != "" {
				t.Request("view-input", settingsID+" "+fill)
				return true
			}
			if run {
				startRun()
				t.Request("say", "Coverage: running the tests")
				return true
			}
		default:
			return true
		}
		if note == "" {
			if err := SaveSettings(file, root, s); err != nil {
				note = "The settings could not be saved: " + err.Error()
			}
		}
		draw(note)
		return true
	})
}

// startRun runs the tests as the run command does, in a process of its own (this one keeps listening).
func startRun() {
	exe, err := os.Executable()
	if err != nil {
		return
	}
	cmd := exec.Command(exe, "run")
	cmd.Env = append(os.Environ(), "TCODE_COMMAND_ID=run")
	if cmd.Start() == nil {
		go cmd.Wait()
	}
}

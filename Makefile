VERSION := 0.5.7
# The Windows build is a preview of its own count, in its version and its files' names: 0.5.7-preview2. The
# update check takes it for 0.5.7 (newer_version), so the next one needs a new VERSION to be offered.
WINDOWS_PREVIEW := 2
# Windows (MSYS2 UCRT64): no VTE, gio-unix or WebKitGTK there. src/platform/vte-win32.c stands in for
# VTE, and src/platform/win32.h, put before every file, gives the POSIX names t-code uses.
ifneq ($(filter Windows_NT,$(OS))$(findstring _NT,$(shell uname -s 2>/dev/null)),)
WIN32   := 1
PKGS    := gtk4 gtksourceview-5 json-glib-1.0 md4c vterm
WEBKIT  := 0
EXE     := .exe
WIN32_CFLAGS := -include platform/win32.h -D_GNU_SOURCE -D__USE_MINGW_ANSI_STDIO=1
# -mwindows: a GUI program, no console window opens with it (src/platform/win32.h: win32_console_init)
WIN32_LIBS   := -lws2_32 -lshlwapi -lbcrypt -liphlpapi -ldwmapi -lcomctl32 -lgdi32 -mwindows
# A test built with APP_CFLAGS (win32.h put before every file) links the shim too; no -mwindows, so it prints.
WIN32_TEST   := src/platform/win32.c src/platform/win32-watch.c src/platform/win32-spawn.c
TEST_TMP     := $(shell cygpath -m /tmp 2>/dev/null)
WIN32_TEST_LIBS := -lgio-2.0 -lgobject-2.0 -lws2_32 -lshlwapi -lbcrypt -liphlpapi -ldwmapi -lcomctl32 -lgdi32
comma   := ,
else
PKGS    := gtk4 gtksourceview-5 json-glib-1.0 vte-2.91-gtk4 gio-unix-2.0 md4c
EXE     :=
endif
# t-code: src/main.c and the feature folders (src/window, src/editor, ...).
APP_SRC := $(wildcard src/*.c src/*/*.c src/*/*/*.c)
APP_HDR := $(wildcard src/*.h src/*/*.h src/*/*/*.h)
TEST_SRC := $(wildcard tests/*.c)
TOOL_SRC := $(wildcard tools/*.c)
CFLAGS  ?= -O2 -g
# format-security: an error in the distributions' package builds, so here too
CFLAGS  += -Wall -Wextra -Werror=format-security -std=c23
# Where 'make install' puts things. t-code finds its data next to itself, so DATADIR must be
# $(PREFIX)/share.
PREFIX     ?= /usr/local
BINDIR     ?= $(PREFIX)/bin
DATADIR    ?= $(PREFIX)/share
# HTML previews (src/editor/preview/web.c) use WebKitGTK when its development files are there; make WEBKIT=0
# builds without it (HTML files then have no preview).
WEBKIT  ?= $(shell pkg-config --exists webkitgtk-6.0 2>/dev/null && echo 1 || echo 0)
ifeq ($(WEBKIT),1)
PKGS    += webkitgtk-6.0
endif
APP_CFLAGS := $(shell pkg-config --cflags $(PKGS) 2>/dev/null) -Isrc -Ibuild $(if $(filter 1,$(WEBKIT)),-DHAVE_WEBKIT) $(WIN32_CFLAGS)

# make DEV=1: the dev variant, to try the latest changes next to an installed t-code. It is
# build/t-code-dev (objects in build/dev/), named t-code-dev for its config, state, cache, socket
# and data folders, with its own app ID and no update check (src/application/identity.h);
# packaging/install.sh --dev installs it.
ifeq ($(DEV),1)
OBJ_DIR     := build/dev/obj
APP_BIN     := build/t-code-dev$(EXE)
APP_VERSION := $(VERSION)-dev+$(shell git rev-parse --short HEAD 2>/dev/null || echo unknown)$(shell git diff --quiet HEAD 2>/dev/null || echo .dirty)
APP_DEFS    := -DTCODE_NAME='"t-code-dev"' -DTCODE_DISPLAY_NAME='"t-code Dev"' \
               -DTCODE_APP_ID='"io.github.suacayipkisi.tcode.Devel"' -DTCODE_DEV=1
all: $(APP_BIN)
else
OBJ_DIR     := build/obj
APP_BIN     := build/t-code$(EXE)
APP_VERSION := $(VERSION)$(if $(WIN32),-preview$(WINDOWS_PREVIEW))
APP_DEFS    :=
all: $(APP_BIN) build/compile_commands.json
endif

# Translations: po/<language>.po (gettext), one line per language in po/LINGUAS, compiled to
# build/locale/<language>/LC_MESSAGES/t-code.mo. t-code reads them itself (src/application/i18n.h).
# make pot: po/t-code.pot from the marked text; make update-po: the .po files merged with it.
LINGUAS := $(shell sed 's/\#.*//' po/LINGUAS 2>/dev/null)
# Without msgfmt (gettext) t-code still builds, in English only.
ifneq ($(shell command -v msgfmt 2>/dev/null),)
MO      := $(foreach l,$(LINGUAS),build/locale/$(l)/LC_MESSAGES/t-code.mo)
else
MO      :=
$(warning msgfmt (gettext) not found: building without translations)
endif
all: $(MO)
# Order-only: a new .po makes a new .mo with the program too, without linking it again.
$(APP_BIN): | $(MO)
build/locale/%/LC_MESSAGES/t-code.mo: po/%.po | build
	@mkdir -p $(dir $@)
	msgfmt --check -o $@ $<
# xgettext 0.23+ prints a "vc-mtime:" line per file it cannot date from git: left out, its other messages kept.
pot: | build
	@xgettext --from-code=UTF-8 --language=C --keyword=_ --keyword=N_ --keyword=C_:1c,2 --keyword=NC_:1c,2 \
	  --keyword=i18n_plural:1,2 --add-comments=TRANSLATORS: --package-name=t-code --package-version=$(VERSION) \
	  --msgid-bugs-address=https://github.com/suacayipkisi/t-code/issues --sort-by-file \
	  -o po/t-code.pot $(sort $(APP_SRC)) 2> build/xgettext.log; status=$$?; \
	  grep -v '^vc-mtime:' build/xgettext.log >&2; exit $$status
update-po: pot
	for l in $(LINGUAS); do msgmerge --quiet --update --backup=none --no-fuzzy-matching po/$$l.po po/t-code.pot || exit 1; done
.PHONY: pot update-po

APP_OBJ := $(patsubst src/%.c,$(OBJ_DIR)/%.o,$(APP_SRC))
APP_DEP := $(APP_OBJ:.o=.d)
APP_OBJ += $(OBJ_DIR)/resources.o
ifdef WIN32
APP_OBJ += $(OBJ_DIR)/t-code-rc.o

# t-code.exe's icon, manifest and version (packaging/windows/t-code.rc). The icon is the SVG drawn at
# the sizes Explorer and the taskbar use, packed by tools/png2ico.c.
ICO_SIZES := 16 20 24 32 40 48 64 128 256
build/png2ico.exe: tools/png2ico.c | build
	$(CC) -std=c11 -O2 -Wall -Wextra -o $@ $<
build/t-code.ico: desktop/io.github.suacayipkisi.tcode.svg build/png2ico.exe | build
	@mkdir -p build/ico
	for s in $(ICO_SIZES); do rsvg-convert -w $$s -h $$s -o build/ico/$$s.png $< || exit 1; done
	build/png2ico.exe $@ $(foreach s,$(ICO_SIZES),build/ico/$(s).png)
$(OBJ_DIR)/t-code-rc.o: packaging/windows/t-code.rc packaging/windows/t-code.manifest build/t-code.ico $(OBJ_DIR)/defines
	@mkdir -p $(dir $@)
	windres -DTCODE_VERSION_RC='$(subst .,$(comma),$(VERSION)),0' -DTCODE_VERSION_STR='\"$(APP_VERSION)\"' \
	  -I. -o $@ $<
endif

# Rewritten only when the defines change (a new commit changes the dev version): the objects rebuild then.
$(OBJ_DIR)/defines: FORCE | build
	@mkdir -p $(dir $@)
	@echo '$(APP_VERSION) webkit=$(WEBKIT) $(subst ',,$(APP_DEFS))' | cmp -s - $@ || \
	  echo '$(APP_VERSION) webkit=$(WEBKIT) $(subst ',,$(APP_DEFS))' > $@
FORCE:

# Log domain per source module: t-code for main/application, t-code-plugin for plugins, t-code-<dir> for the rest.
log_domain = $(if $(filter src/application/% src/main.c,$(1)),t-code,$(if $(filter src/plugins/%,$(1)),t-code-plugin,t-code-$(word 2,$(subst /, ,$(1)))))

$(OBJ_DIR)/%.o: src/%.c build/license.h $(OBJ_DIR)/defines Makefile | build
	@mkdir -p $(dir $@)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(APP_CFLAGS) -DTCODE_VERSION='"$(APP_VERSION)"' -DG_LOG_DOMAIN='"$(call log_domain,$<)"' $(APP_DEFS) -MMD -MP -c -o $@ $<

$(APP_BIN): $(APP_OBJ) Makefile | build
	$(CC) $(CFLAGS) -o $@ $(APP_OBJ) $(LDFLAGS) $(shell pkg-config --libs $(PKGS)) $(WIN32_LIBS)

-include $(APP_DEP)

# t-code's icons built into the binary as resources, laid out for the icon theme (src/window/theme.h):
# the file icons assets/icons/{dark,light}/<kind>.svg as scalable/apps/tcode-file-<kind>[-light].svg
# (src/files/icons.h), the interface's assets/icons/ui/<name>.svg as
# scalable/actions/tcode-<name>-symbolic.svg (one color, fills only: GTK paints them in the text's
# color). They stay SVG: the icon theme draws them at each size and scale.
ICON_SVG := $(wildcard assets/icons/dark/*.svg assets/icons/light/*.svg)
UI_SVG   := $(wildcard assets/icons/ui/*.svg)
# t-code's own icon too, as scalable/apps/tcode-logo.svg (the top left dock's header shows it).
LOGO_SVG := desktop/io.github.suacayipkisi.tcode.svg
# and the interface font, Inter (window/theme.c), under /io/github/suacayipkisi/tcode/fonts
UI_FONT  := assets/fonts/InterVariable.ttf
build/resources.xml: $(ICON_SVG) $(UI_SVG) $(LOGO_SVG) $(UI_FONT) Makefile | build
	@( echo '<?xml version="1.0" encoding="UTF-8"?>'; \
	   echo '<gresources><gresource prefix="/io/github/suacayipkisi/tcode/icons">'; \
	   for f in $(ICON_SVG); do n=$$(basename $$f .svg); case $$f in */light/*) n=$$n-light;; esac; \
	     echo "<file alias=\"scalable/apps/tcode-file-$$n.svg\">$$f</file>"; done; \
	   for f in $(UI_SVG); do \
	     echo "<file alias=\"scalable/actions/tcode-$$(basename $$f .svg)-symbolic.svg\">$$f</file>"; done; \
	   echo "<file alias=\"scalable/apps/tcode-logo.svg\">$(LOGO_SVG)</file>"; \
	   echo '</gresource><gresource prefix="/io/github/suacayipkisi/tcode/fonts">'; \
	   echo "<file alias=\"InterVariable.ttf\">$(UI_FONT)</file>"; \
	   echo '</gresource></gresources>' ) > $@
build/resources.c: build/resources.xml $(ICON_SVG) $(UI_SVG) $(LOGO_SVG) $(UI_FONT)
	glib-compile-resources --sourcedir=. --generate-source --target=$@ $<
$(OBJ_DIR)/resources.o: build/resources.c
	@mkdir -p $(dir $@)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(APP_CFLAGS) -c -o $@ $<

# LICENSE as a C string for the About window (src/dialogs/about.c).
build/license.h: LICENSE | build
	sed 's/\\/\\\\/g; s/"/\\"/g; s/.*/"&\\n"/' $< > $@

# clangd is a Windows program there: it knows no /c/..., and finds the headers through the compiler's path.
ifdef WIN32
DB_DIR = $(shell cygpath -m "$(CURDIR)")
DB_CC  = $(shell cygpath -m "$$(command -v cc)") --target=$(shell cc -dumpmachine)
else
DB_DIR = $(CURDIR)
DB_CC  = cc
endif
# How each file is compiled, so clangd (in t-code or another editor) finds the GTK, VTE and md4c headers.
build/compile_commands.json: Makefile $(APP_SRC) $(TEST_SRC) $(TOOL_SRC) | build
	@( printf '['; sep=; \
	   for f in $(APP_SRC); do \
	     d=$$(case $$f in src/application/*|src/main.c) echo t-code;; src/plugins/*) echo t-code-plugin;; *) printf 't-code-%s' "$${f#src/}" | cut -d/ -f1;; esac); \
	     printf '%s\n  {"directory": "%s", "file": "%s", "command": "$(DB_CC) %s -DTCODE_VERSION=\\\\\\"%s\\\\\\" -DG_LOG_DOMAIN=\\\\\\"%s\\\\\\" -c %s"}' \
	       "$$sep" "$(DB_DIR)" "$$f" "$(CFLAGS) $(APP_CFLAGS)" "$(VERSION)" "$$d" "$$f"; sep=,; done; \
	   for f in $(TEST_SRC); do \
	     printf '%s\n  {"directory": "%s", "file": "%s", "command": "$(DB_CC) %s -DTCODE_VERSION=\\\\\\"%s\\\\\\" -c %s"}' \
	       "$$sep" "$(DB_DIR)" "$$f" "$(CFLAGS) $(APP_CFLAGS)" "$(VERSION)" "$$f"; sep=,; done; \
	   for f in $(TOOL_SRC); do \
	     printf '%s\n  {"directory": "%s", "file": "%s", "command": "$(DB_CC) %s -c %s"}' \
	       "$$sep" "$(DB_DIR)" "$$f" "$(CFLAGS)" "$$f"; sep=,; done; \
	   printf '\n]\n' ) > $@

# Tests: searchmatch.c, editor/text/detect.c, git/linediff.c, git/vcs.c and files/{fileops,folder,gitmarks}.c alone (GLib); the Search
# panel, editing, Source Control, the Files panel and About in a window (they need a display for some or all of
# their tests).
build/test-searchmatch: tests/test_searchmatch.c tests/util.h src/search/searchmatch.c src/search/searchmatch.h | build
	$(CC) $(CFLAGS) -Isrc $(shell pkg-config --cflags gio-2.0) $(WIN32_CFLAGS) -o $@ tests/test_searchmatch.c \
	  src/search/searchmatch.c $(WIN32_TEST) $(shell pkg-config --libs gio-2.0) $(WIN32_TEST_LIBS)

build/test-search-panel: tests/test_search_panel.c tests/util.h tests/widgets.h src/search/search.c src/search/searchmatch.c src/window/palette.c \
                         src/popups/contextmenu.c src/application/i18n.c $(APP_HDR) | build
	$(CC) $(CFLAGS) $(APP_CFLAGS) -o $@ tests/test_search_panel.c src/search/search.c src/search/searchmatch.c \
	  src/window/palette.c src/popups/contextmenu.c src/application/i18n.c \
	  $(WIN32_TEST) $(shell pkg-config --libs $(PKGS)) $(WIN32_TEST_LIBS)

build/test-linediff: tests/test_linediff.c tests/util.h src/git/linediff.c src/git/linediff.h | build
	$(CC) $(CFLAGS) -Isrc $(shell pkg-config --cflags glib-2.0) -o $@ tests/test_linediff.c src/git/linediff.c \
	  $(shell pkg-config --libs glib-2.0)

build/test-lspinstall: tests/test_lspinstall.c tests/util.h src/lsp/install.c src/lsp/install.h | build
	$(CC) $(CFLAGS) -Isrc $(shell pkg-config --cflags glib-2.0) -o $@ tests/test_lspinstall.c src/lsp/install.c \
	  $(shell pkg-config --libs glib-2.0)

build/test-langenv: tests/test_langenv.c tests/util.h src/project/langenv.c src/project/langenv.h | build
	$(CC) $(CFLAGS) -Isrc $(shell pkg-config --cflags json-glib-1.0) $(WIN32_CFLAGS) -o $@ tests/test_langenv.c \
	  src/project/langenv.c $(WIN32_TEST) $(shell pkg-config --libs json-glib-1.0) $(WIN32_TEST_LIBS)

build/test-trust: tests/test_trust.c tests/util.h src/project/trust.c src/project/trust.h | build
	$(CC) $(CFLAGS) -Isrc $(shell pkg-config --cflags gio-2.0) $(WIN32_CFLAGS) -o $@ tests/test_trust.c src/project/trust.c src/application/i18n.c \
	  $(WIN32_TEST) $(shell pkg-config --libs gio-2.0) $(WIN32_TEST_LIBS)

build/test-detect: tests/test_detect.c tests/util.h src/editor/text/detect.c src/editor/text/detect.h src/editor/text/indentconf.c \
                   src/editor/text/indentconf.h src/editor/text/blocks.c src/editor/text/blocks.h | build
	$(CC) $(CFLAGS) -Isrc $(shell pkg-config --cflags glib-2.0) $(WIN32_CFLAGS) -o $@ tests/test_detect.c \
	  src/editor/text/detect.c src/editor/text/indentconf.c src/editor/text/blocks.c $(WIN32_TEST) \
	  $(shell pkg-config --libs glib-2.0) $(WIN32_TEST_LIBS)

# The editor page's files (with the language server client) are included by the tests through
# tests/editor_page.h, to reach their static functions. test-lsp runs itself with --fake-server as
# the language server.
PAGE_SRC := $(filter-out src/editor/tabs.c src/editor/editor.c $(wildcard src/editor/preview/*.c),$(wildcard src/editor/*.c src/editor/*/*.c)) \
            $(wildcard src/lsp/*.c src/lsp/*/*.c) src/git/linediff.c src/git/vcs.c src/window/palette.c src/project/langenv.c src/application/errtail.c src/application/i18n.c tests/editor_page.h
build/test-editing: tests/test_editing.c tests/widgets.h tests/util.h tests/display.h $(PAGE_SRC) $(APP_HDR) | build
	$(CC) $(CFLAGS) $(APP_CFLAGS) -o $@ tests/test_editing.c $(WIN32_TEST) $(shell pkg-config --libs $(PKGS)) $(WIN32_TEST_LIBS)

build/test-lsp: tests/test_lsp.c tests/widgets.h tests/fake_server.h tests/util.h $(PAGE_SRC) $(APP_HDR) | build
	$(CC) $(CFLAGS) $(APP_CFLAGS) $(if $(WIN32),-DTEST_TMP='"$(TEST_TMP)"' -DTEST_TMP_URI='"file:///$(TEST_TMP)"') -o $@ \
	  tests/test_lsp.c $(WIN32_TEST) $(shell pkg-config --libs $(PKGS)) $(WIN32_TEST_LIBS)

# The log file (GLib-only).
build/test-log: tests/test_log.c tests/util.h src/application/log.c src/application/log.h | build
	$(CC) $(CFLAGS) -Isrc $(shell pkg-config --cflags glib-2.0) $(WIN32_CFLAGS) -o $@ tests/test_log.c $(WIN32_TEST) \
	  $(shell pkg-config --libs glib-2.0) $(WIN32_TEST_LIBS)

# The command line (GIO-only).
CLI_PKGS := $(if $(WIN32),gio-2.0,gio-unix-2.0) json-glib-1.0 # no gio-unix on Windows
build/test-cli: tests/test_cli.c src/application/cli.c src/application/application.h src/project/run/programs.c src/project/run/programs.h | build
	$(CC) $(CFLAGS) -Isrc $(shell pkg-config --cflags $(CLI_PKGS)) $(WIN32_CFLAGS) -o $@ tests/test_cli.c \
	  src/project/run/programs.c $(WIN32_TEST) $(shell pkg-config --libs $(CLI_PKGS)) $(WIN32_TEST_LIBS)

# Build / Run / Test on Windows without sh: the cmd scripts, and the programs a build made (text only).
BATCH_SRC := src/project/run/batch.c src/project/run/tasks.c src/project/run/languages.c src/project/run/programs.c \
             src/project/langenv.c src/lsp/json.c src/application/i18n.c
build/test-batch: tests/test_batch.c tests/util.h $(BATCH_SRC) src/project/run/runner.h src/project/run/programs.h $(APP_HDR) | build
	$(CC) $(CFLAGS) $(APP_CFLAGS) -o $@ tests/test_batch.c $(BATCH_SRC) $(WIN32_TEST) $(shell pkg-config --libs $(PKGS)) \
	  $(WIN32_TEST_LIBS)

# The Testing panel's helpers for Windows (what its sh scripts do on Linux), GLib-only.
build/test-helpers: tests/test_helpers.c tests/util.h src/testing/helpers.c src/testing/helpers.h | build
	$(CC) $(CFLAGS) -Isrc $(shell pkg-config --cflags glib-2.0) -o $@ tests/test_helpers.c src/testing/helpers.c \
	  $(shell pkg-config --libs glib-2.0)

# The debugger's protocol client against gdb (skipped without one).
DAP_SRC := src/debug/dap.c src/debug/adapters.c src/lsp/channel.c src/lsp/json.c src/application/errtail.c src/application/i18n.c
build/test-debug: tests/test_debug.c tests/util.h $(DAP_SRC) src/debug/dap.h src/debug/adapters.h src/lsp/channel.h src/lsp/json.h | build
	$(CC) $(CFLAGS) $(WIN32_CFLAGS) -Isrc $(shell pkg-config --cflags $(CLI_PKGS)) -o $@ tests/test_debug.c $(DAP_SRC) \
	  $(WIN32_TEST) $(if $(WIN32),src/platform/win32-socket.c) $(shell pkg-config --libs $(CLI_PKGS)) $(WIN32_TEST_LIBS)

SCM_SRC := $(wildcard src/git/scm/*.c)
build/test-scm: tests/test_scm.c tests/widgets.h tests/util.h tests/display.h $(SCM_SRC) src/git/gitstatus.c src/git/repos.c src/git/vcs.c src/git/patch.c src/popups/contextmenu.c src/window/palette.c src/application/i18n.c $(APP_HDR) | build
	$(CC) $(CFLAGS) $(APP_CFLAGS) -o $@ tests/test_scm.c $(SCM_SRC) src/git/repos.c src/git/vcs.c src/git/patch.c src/popups/contextmenu.c src/window/palette.c src/application/i18n.c \
	  $(WIN32_TEST) $(shell pkg-config --libs $(PKGS)) $(WIN32_TEST_LIBS)

# The repositories inside a project (GLib-only), against real ones.
build/test-repos: tests/test_repos.c tests/util.h src/git/repos.c src/git/repos.h src/git/vcs.c src/git/vcs.h | build
	$(CC) $(CFLAGS) -Isrc $(shell pkg-config --cflags glib-2.0) $(WIN32_CFLAGS) -o $@ tests/test_repos.c src/git/repos.c \
	  src/git/vcs.c $(WIN32_TEST) $(shell pkg-config --libs glib-2.0) $(WIN32_TEST_LIBS)

# Mercurial and Subversion in git's formats (GLib-only): recorded answers, then real repositories
# (skipped without hg or svn).
build/test-vcs: tests/test_vcs.c tests/util.h src/git/vcs.c src/git/vcs.h | build
	$(CC) $(CFLAGS) -Isrc $(shell pkg-config --cflags gio-2.0) -o $@ tests/test_vcs.c src/git/vcs.c \
	  $(shell pkg-config --libs gio-2.0)

# The Testing panel's frameworks (GLib-only): recorded output, then real projects (each skipped without its tool).
build/test-frameworks: tests/test_frameworks.c src/testing/frameworks.c src/testing/frameworks.h src/testing/helpers.c \
  src/testing/helpers.h | build
	$(CC) $(CFLAGS) -Isrc $(shell pkg-config --cflags json-glib-1.0) $(WIN32_CFLAGS) -o $@ tests/test_frameworks.c \
	  src/testing/frameworks.c src/testing/helpers.c $(WIN32_TEST) $(shell pkg-config --libs json-glib-1.0) $(WIN32_TEST_LIBS)

# The Testing panel, against a fake go.
TESTING_SRC := src/testing/testing.c src/application/i18n.c src/testing/marks.c src/testing/frameworks.c src/project/langenv.c src/window/palette.c \
  $(if $(WIN32),src/testing/helpers.c)
build/test-testing: tests/test_testing.c tests/widgets.h tests/util.h $(TESTING_SRC) $(APP_HDR) | build
	$(CC) $(CFLAGS) $(APP_CFLAGS) -o $@ tests/test_testing.c $(TESTING_SRC) $(WIN32_TEST) $(shell pkg-config --libs $(PKGS)) $(WIN32_TEST_LIBS)

build/test-gitpatch: tests/test_gitpatch.c tests/util.h src/git/patch.c src/git/patch.h | build
	$(CC) $(CFLAGS) -Isrc $(shell pkg-config --cflags glib-2.0) -o $@ tests/test_gitpatch.c src/git/patch.c \
	  $(shell pkg-config --libs glib-2.0)

FILES_GIO := src/files/fileops.c src/files/folder.c src/files/gitmarks.c src/files/icons.c
build/test-fileops: tests/test_fileops.c tests/util.h $(FILES_GIO) $(FILES_GIO:.c=.h) | build
	$(CC) $(CFLAGS) -Isrc $(shell pkg-config --cflags gio-2.0) $(WIN32_CFLAGS) -o $@ tests/test_fileops.c $(FILES_GIO) src/application/i18n.c \
	  $(WIN32_TEST) $(shell pkg-config --libs gio-2.0) $(WIN32_TEST_LIBS)

# The Files panel; tests/test_files.c includes src/files/files.c, rows.c and actions.c for their static functions.
build/test-files: tests/test_files.c tests/widgets.h tests/util.h $(wildcard src/files/*.c) src/application/i18n.c src/git/vcs.c src/window/palette.c src/project/templates.c build/resources.c $(APP_HDR) | build
	$(CC) $(CFLAGS) $(APP_CFLAGS) -o $@ tests/test_files.c $(FILES_GIO) src/git/vcs.c src/window/palette.c src/project/templates.c src/application/i18n.c build/resources.c \
	  $(WIN32_TEST) $(shell pkg-config --libs $(PKGS)) $(WIN32_TEST_LIBS)

# A whole window (every module but main.c), one program per area: tests/test_window_<area>.c on tests/whole_window.h.
# t-code's sources are compiled once for all of them, without the log domains (build/obj has those).
WINDOW_TESTS := $(patsubst tests/test_window_%.c,window-%,$(sort $(wildcard tests/test_window_*.c)))
WINDOW_TEST_HDR := tests/whole_window.h tests/util.h tests/widgets.h tests/display.h tests/ed25519_sign.h
WINDOW_SRC := $(filter-out src/main.c,$(APP_SRC))
WINDOW_OBJ := $(patsubst src/%.c,build/test-obj/%.o,$(WINDOW_SRC)) build/test-obj/resources.o
build/test-obj/%.o: src/%.c build/license.h Makefile | build
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) $(APP_CFLAGS) -DTCODE_VERSION='"$(VERSION)"' -MMD -MP -c -o $@ $<
build/test-obj/resources.o: build/resources.c | build
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) $(APP_CFLAGS) -c -o $@ $<
-include $(WINDOW_OBJ:.o=.d)
$(addprefix build/test-,$(WINDOW_TESTS)): build/test-window-%: tests/test_window_%.c $(WINDOW_TEST_HDR) $(APP_HDR) $(WINDOW_OBJ)
	$(CC) $(CFLAGS) $(APP_CFLAGS) -DTCODE_VERSION='"$(VERSION)"' -o $@ $< $(WINDOW_OBJ) $(shell pkg-config --libs $(PKGS)) \
	  $(WIN32_TEST_LIBS)

build/test-about: tests/test_about.c tests/widgets.h tests/util.h src/dialogs/about.c src/application/i18n.c $(APP_HDR) build/license.h | build
	$(CC) $(CFLAGS) $(APP_CFLAGS) -DTCODE_VERSION='"$(VERSION)"' -o $@ tests/test_about.c src/application/i18n.c \
	  $(WIN32_TEST) $(if $(WIN32),src/platform/vte-win32.c) $(shell pkg-config --libs $(PKGS)) $(WIN32_TEST_LIBS)
# Drawing on the graphics card and moving windows on Windows (nothing to test elsewhere).
build/test-gpu: tests/test_gpu.c src/platform/win32-gpu.c src/platform/win32-gpu.h src/platform/win32-snap.c src/platform/win32-snap.h | build
	$(CC) $(CFLAGS) $(APP_CFLAGS) -o $@ tests/test_gpu.c src/platform/win32-gpu.c $(WIN32_TEST) \
	  $(shell pkg-config --libs $(PKGS)) $(WIN32_TEST_LIBS)

build/test-welcome: tests/test_welcome.c tests/util.h tests/widgets.h src/dialogs/welcome.c src/application/i18n.c src/dialogs/welcome.h | build
	$(CC) $(CFLAGS) $(APP_CFLAGS) -DTCODE_VERSION='"$(VERSION)"' -o $@ tests/test_welcome.c src/application/i18n.c \
	  $(WIN32_TEST) $(shell pkg-config --libs $(PKGS)) $(WIN32_TEST_LIBS)
build/test-plugins: tests/test_plugins.c tests/util.h src/files/fileops.c src/plugins/registry.c src/plugins/tapi.c src/plugins/ed25519.c src/plugins/plugins.c src/plugins/plugins.h src/lsp/servers.c src/lsp/servers.h $(wildcard tests/plugins/*/plugin.json) $(APP_HDR) | build
	$(CC) $(CFLAGS) $(APP_CFLAGS) -o $@ tests/test_plugins.c src/files/fileops.c src/plugins/registry.c src/plugins/tapi.c src/plugins/ed25519.c src/application/i18n.c $(WIN32_TEST) $(shell pkg-config --libs $(PKGS)) $(WIN32_TEST_LIBS)

UPDATE_SRC := src/update/update.c src/update/install.c src/plugins/ed25519.c src/application/i18n.c
build/test-update: tests/test_update.c tests/util.h tests/ed25519_sign.h $(UPDATE_SRC) src/update/update.h src/update/install.h $(APP_HDR) | build
	$(CC) $(CFLAGS) $(APP_CFLAGS) -DTCODE_VERSION='"$(VERSION)"' -o $@ tests/test_update.c $(UPDATE_SRC) \
	  $(WIN32_TEST) $(shell pkg-config --libs $(PKGS)) $(WIN32_TEST_LIBS)

build/test-templates: tests/test_templates.c tests/util.h src/project/templates.c src/project/templates.h | build
	$(CC) $(CFLAGS) -Isrc $(shell pkg-config --cflags glib-2.0) $(WIN32_CFLAGS) -o $@ tests/test_templates.c \
	  src/project/templates.c src/application/i18n.c $(WIN32_TEST) $(shell pkg-config --libs glib-2.0) $(WIN32_TEST_LIBS)

# Translations (GLib-only): .mo files made by msgfmt, read back.
build/test-i18n: tests/test_i18n.c src/application/i18n.c src/application/i18n.h | build
	$(CC) $(CFLAGS) -Isrc $(shell pkg-config --cflags glib-2.0) -o $@ tests/test_i18n.c src/application/i18n.c \
	  $(shell pkg-config --libs glib-2.0)

build/test-processes: tests/test_processes.c tests/util.h src/application/processes.c src/application/processes.h | build
	$(CC) $(CFLAGS) $(WIN32_CFLAGS) -Isrc $(shell pkg-config --cflags glib-2.0) -o $@ tests/test_processes.c \
	  src/application/processes.c $(WIN32_TEST) $(shell pkg-config --libs glib-2.0) $(WIN32_TEST_LIBS)

build/test-children: tests/test_children.c tests/util.h src/application/children.c src/application/children.h | build
	$(CC) $(CFLAGS) $(WIN32_CFLAGS) -Isrc $(shell pkg-config --cflags glib-2.0) -o $@ tests/test_children.c \
	  src/application/children.c $(WIN32_TEST) $(shell pkg-config --libs glib-2.0) $(WIN32_TEST_LIBS)

build/test-shellenv: tests/test_shellenv.c tests/util.h src/application/shellenv.c src/application/shellenv.h | build
	$(CC) $(CFLAGS) -Isrc $(shell pkg-config --cflags gio-2.0) $(WIN32_CFLAGS) -o $@ tests/test_shellenv.c \
	  src/application/shellenv.c $(WIN32_TEST) $(shell pkg-config --libs gio-2.0) $(WIN32_TEST_LIBS)

build/test-errtail: tests/test_errtail.c tests/util.h src/application/errtail.c src/application/errtail.h | build
	$(CC) $(CFLAGS) -Isrc $(shell pkg-config --cflags gio-2.0) -o $@ tests/test_errtail.c src/application/errtail.c \
	  $(shell pkg-config --libs gio-2.0)

build/test-registry: tests/test_registry.c tests/util.h tests/ed25519_sign.h src/plugins/registry.c src/plugins/registry.h src/plugins/tapi.c src/plugins/tapi.h src/plugins/ed25519.c src/plugins/ed25519.h | build
	$(CC) $(CFLAGS) -Isrc $(shell pkg-config --cflags json-glib-1.0 gio-2.0) -o $@ tests/test_registry.c \
	  src/plugins/registry.c src/plugins/tapi.c src/plugins/ed25519.c src/application/i18n.c \
	  $(shell pkg-config --libs json-glib-1.0 gio-2.0)

build/test-recovery: tests/test_recovery.c tests/util.h src/editor/recovery.c src/editor/recovery.h $(APP_HDR) | build
	$(CC) $(CFLAGS) $(APP_CFLAGS) -o $@ tests/test_recovery.c src/editor/recovery.c src/application/i18n.c \
	  $(WIN32_TEST) $(shell pkg-config --libs $(PKGS)) $(WIN32_TEST_LIBS)


# Every test program, in the order they run. All of them run, and the plugins' tests after them, also
# when one fails: each failure is written to $(FAILED), listed at the end, and fails make test.
TEST_PROGRAMS := searchmatch i18n log cli children shellenv errtail processes templates detect langenv batch helpers trust lspinstall linediff fileops lsp debug search-panel editing scm gitpatch repos vcs frameworks testing files $(WINDOW_TESTS) about welcome plugins update recovery registry gpu
FAILED := build/test-failed
# Some of them check the Turkish text: an old .mo would fail them.
$(addprefix build/test-,$(TEST_PROGRAMS)): | $(MO)
ifneq ($(WIN32),)
# gcc names a Windows program build/test-x.exe, while its rule is build/test-x: so that
# "make build/test-x.exe" builds it too (without this rule make found the old .exe, had no rule for it,
# and built nothing)
build/test-%.exe: build/test-% ;
endif
test: $(addprefix build/test-,$(TEST_PROGRAMS))
	@rm -f $(FAILED)
	for t in $(TEST_PROGRAMS); do echo "build/test-$$t"; build/test-$$t || echo "test-$$t" >> $(FAILED); done
	for d in plugins/builtin/*/; do ls $$d/test_*.py >/dev/null 2>&1 || continue; \
	  (cd $$d && PYTHONDONTWRITEBYTECODE=1 python3 -m unittest -q) || echo "python: $$d" >> $(FAILED); done
	# plugins in C (pomodoro): their test_*.c, built and run
	for t in plugins/builtin/*/test_*.c; do test -f $$t || continue; \
	  $(CC) -std=c11 -Wall -Wextra -Werror -o build/$$(basename $$t .c) $$t $(if $(WIN32),-lws2_32) && build/$$(basename $$t .c) || echo "c: $$t" >> $(FAILED); done
	# plugins in C++ (word-count): their test_*.cpp, built and run
	for t in plugins/builtin/*/test_*.cpp; do test -f $$t || continue; \
	  $(CXX) -std=c++17 -Wall -Wextra -Werror -o build/$$(basename $$t .cpp) $$t $(if $(WIN32),-lws2_32) && build/$$(basename $$t .cpp) || echo "c++: $$t" >> $(FAILED); done
	# plugins in Go (format-on-save): go test, when go is there
	for d in plugins/builtin/*/; do test -f $$d/go.mod || continue; \
	  if command -v go >/dev/null; then (cd $$d && GOTOOLCHAIN=local GOPROXY=off go test ./...) || echo "go: $$d" >> $(FAILED); \
	  else echo "no go: $$d not tested"; fi; done
	# plugins in JavaScript (targets): node --test, when node is there
	for t in plugins/builtin/*/test_*.js; do test -f $$t || continue; \
	  if command -v node >/dev/null; then node --test $$t >/dev/null || { node --test $$t; echo "node: $$t" >> $(FAILED); }; \
	  else echo "no node: $$t not tested"; fi; done
	# plugins in Perl (forge-link): their test_*.pl
	for t in plugins/builtin/*/test_*.pl; do test -f $$t || continue; \
	  if command -v perl >/dev/null; then perl $$t >/dev/null || { perl $$t; echo "perl: $$t" >> $(FAILED); }; \
	  else echo "no perl: $$t not tested"; fi; done
	# plugins in Rust (todos): their own tests, when cargo is there
	for d in plugins/builtin/*/; do test -f $$d/Cargo.toml || continue; \
	  if command -v cargo >/dev/null; then CARGO_TARGET_DIR=$(CURDIR)/build/cargo cargo test -q --offline --locked \
	    --manifest-path $$d/Cargo.toml || echo "cargo: $$d" >> $(FAILED); else echo "no cargo: $$d not tested"; fi; done
	# each plugin carries its own copy of the shared files: they must stay the same
	for f in plugins/builtin/*/tcode.py; do cmp -s $$f plugins/builtin/matlab/tcode.py || { echo "$$f differs" | tee -a $(FAILED); }; done
	for f in plugins/builtin/*/tcode.go; do cmp -s $$f plugins/builtin/format-on-save/tcode.go || { echo "$$f differs" | tee -a $(FAILED); }; done
	for f in plugins/builtin/*/mlang.py; do cmp -s $$f plugins/builtin/matlab/mlang.py || { echo "$$f differs" | tee -a $(FAILED); }; done
	for f in attach.rs json.rs tcode.rs; do for d in agy opencode; do \
	  cmp -s plugins/builtin/$$d/src/$$f plugins/builtin/claude-code/src/$$f || { echo "$$d/src/$$f differs" | tee -a $(FAILED); }; done; done
	for f in acp.rs main.rs; do cmp -s plugins/builtin/opencode/src/$$f plugins/builtin/agy/src/$$f || \
	  { echo "opencode/src/$$f differs" | tee -a $(FAILED); }; done
	@if [ -s $(FAILED) ]; then echo "Failed:"; sed 's/^/  /' $(FAILED); exit 1; fi; echo "All tests passed."

# The tests that need no display again, under AddressSanitizer and UBSan: out-of-bounds access, use
# after free, undefined behavior, and (LeakSanitizer, at exit) every block that was not freed.
ASAN_FLAGS := -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=all \
              -Wall -Wextra -std=c23 -Isrc
ASAN_ENV   := G_DEBUG=gc-friendly ASAN_OPTIONS=detect_leaks=1:abort_on_error=0 \
              LSAN_OPTIONS=suppressions=$(CURDIR)/tests/lsan.supp:print_suppressions=0

# Real-use scenarios: build/t-code on its own Xvfb, driven by xdotool's real keys and clicks
# (tests/scenarios.sh; skipped without Xvfb or xdotool).
test-scenarios: all
	tests/scenarios.sh

# The same on a big repository (tests/big-repo.sh: generated, or BIG_REPO=<path>): how long the window
# stops in each step; slow, run it by hand.
test-big: all
	tests/big-repo.sh $(BIG_REPO)

# Refuses new fixed waits in the tests (tools/lint-tests.py; CI's format job runs it too).
lint-tests:
	tools/lint-tests.py

test-asan: | build
	mkdir -p build/asan
	$(CC) $(ASAN_FLAGS) -Isrc $(shell pkg-config --cflags glib-2.0) -o build/asan/test-log \
	  tests/test_log.c $(shell pkg-config --libs glib-2.0)
	$(ASAN_ENV) build/asan/test-log
	$(CC) $(ASAN_FLAGS) $(shell pkg-config --cflags glib-2.0) -o build/asan/test-i18n \
	  tests/test_i18n.c src/application/i18n.c $(shell pkg-config --libs glib-2.0)
	$(ASAN_ENV) build/asan/test-i18n
	$(CC) $(ASAN_FLAGS) -Isrc $(shell pkg-config --cflags gio-unix-2.0 json-glib-1.0) -o build/asan/test-cli \
	  tests/test_cli.c src/project/run/programs.c $(shell pkg-config --libs gio-unix-2.0 json-glib-1.0)
	$(ASAN_ENV) build/asan/test-cli
	$(CC) $(ASAN_FLAGS) $(shell pkg-config --cflags glib-2.0) -o build/asan/test-children \
	  tests/test_children.c src/application/children.c $(shell pkg-config --libs glib-2.0)
	$(ASAN_ENV) build/asan/test-children
	$(CC) $(ASAN_FLAGS) $(shell pkg-config --cflags gio-2.0) -o build/asan/test-shellenv \
	  tests/test_shellenv.c src/application/shellenv.c $(shell pkg-config --libs gio-2.0)
	$(ASAN_ENV) build/asan/test-shellenv
	$(CC) $(ASAN_FLAGS) $(shell pkg-config --cflags gio-2.0) -o build/asan/test-errtail \
	  tests/test_errtail.c src/application/errtail.c $(shell pkg-config --libs gio-2.0)
	$(ASAN_ENV) build/asan/test-errtail
	$(CC) $(ASAN_FLAGS) $(shell pkg-config --cflags glib-2.0) -o build/asan/test-processes \
	  tests/test_processes.c src/application/processes.c $(shell pkg-config --libs glib-2.0)
	$(ASAN_ENV) build/asan/test-processes
	$(CC) $(ASAN_FLAGS) $(shell pkg-config --cflags glib-2.0) -o build/asan/test-templates \
	  tests/test_templates.c src/project/templates.c src/application/i18n.c $(shell pkg-config --libs glib-2.0)
	$(ASAN_ENV) build/asan/test-templates
	$(CC) $(ASAN_FLAGS) $(shell pkg-config --cflags gio-2.0) -o build/asan/test-searchmatch \
	  tests/test_searchmatch.c src/search/searchmatch.c $(shell pkg-config --libs gio-2.0)
	$(CC) $(ASAN_FLAGS) $(shell pkg-config --cflags glib-2.0) -o build/asan/test-detect \
	  tests/test_detect.c src/editor/text/detect.c src/editor/text/indentconf.c src/editor/text/blocks.c \
	  $(shell pkg-config --libs glib-2.0)
	$(ASAN_ENV) build/asan/test-searchmatch
	$(CC) $(ASAN_FLAGS) $(shell pkg-config --cflags glib-2.0) -o build/asan/test-linediff \
	  tests/test_linediff.c src/git/linediff.c $(shell pkg-config --libs glib-2.0)
	$(CC) $(ASAN_FLAGS) $(shell pkg-config --cflags glib-2.0) -o build/asan/test-gitpatch \
	  tests/test_gitpatch.c src/git/patch.c $(shell pkg-config --libs glib-2.0)
	$(CC) $(ASAN_FLAGS) $(shell pkg-config --cflags gio-2.0) -o build/asan/test-fileops \
	  tests/test_fileops.c $(FILES_GIO) src/application/i18n.c $(shell pkg-config --libs gio-2.0)
	$(ASAN_ENV) build/asan/test-detect
	$(CC) $(ASAN_FLAGS) $(shell pkg-config --cflags json-glib-1.0) -o build/asan/test-langenv \
	  tests/test_langenv.c src/project/langenv.c $(shell pkg-config --libs json-glib-1.0)
	$(ASAN_ENV) build/asan/test-langenv
	$(CC) $(ASAN_FLAGS) $(APP_CFLAGS) -o build/asan/test-batch tests/test_batch.c $(BATCH_SRC) \
	  $(shell pkg-config --libs $(PKGS) 2>/dev/null)
	$(ASAN_ENV) build/asan/test-batch
	$(CC) $(ASAN_FLAGS) $(shell pkg-config --cflags glib-2.0) -o build/asan/test-helpers \
	  tests/test_helpers.c src/testing/helpers.c $(shell pkg-config --libs glib-2.0)
	$(ASAN_ENV) build/asan/test-helpers
	$(CC) $(ASAN_FLAGS) $(shell pkg-config --cflags gio-2.0) -o build/asan/test-trust \
	  tests/test_trust.c src/project/trust.c src/application/i18n.c $(shell pkg-config --libs gio-2.0)
	$(ASAN_ENV) build/asan/test-trust
	$(CC) $(ASAN_FLAGS) $(shell pkg-config --cflags glib-2.0) -o build/asan/test-lspinstall \
	  tests/test_lspinstall.c src/lsp/install.c $(shell pkg-config --libs glib-2.0)
	$(ASAN_ENV) build/asan/test-lspinstall
	$(ASAN_ENV) build/asan/test-linediff
	$(ASAN_ENV) build/asan/test-gitpatch
	$(CC) $(ASAN_FLAGS) $(shell pkg-config --cflags glib-2.0) -o build/asan/test-repos \
	  tests/test_repos.c src/git/repos.c src/git/vcs.c $(shell pkg-config --libs glib-2.0)
	$(ASAN_ENV) build/asan/test-repos
	$(CC) $(ASAN_FLAGS) $(shell pkg-config --cflags gio-2.0) -o build/asan/test-vcs \
	  tests/test_vcs.c src/git/vcs.c $(shell pkg-config --libs gio-2.0)
	$(ASAN_ENV) build/asan/test-vcs
	$(CC) $(ASAN_FLAGS) $(shell pkg-config --cflags json-glib-1.0) -o build/asan/test-frameworks \
	  tests/test_frameworks.c src/testing/frameworks.c src/testing/helpers.c $(shell pkg-config --libs json-glib-1.0)
	$(ASAN_ENV) build/asan/test-frameworks
	$(ASAN_ENV) build/asan/test-fileops
	$(CC) $(ASAN_FLAGS) $(shell pkg-config --cflags json-glib-1.0 gio-unix-2.0) -o build/asan/test-debug \
	  tests/test_debug.c $(DAP_SRC) $(shell pkg-config --libs json-glib-1.0 gio-unix-2.0)
	$(ASAN_ENV) build/asan/test-debug
	$(CC) $(ASAN_FLAGS) $(APP_CFLAGS) -o build/asan/test-plugins \
	  tests/test_plugins.c src/files/fileops.c src/plugins/registry.c src/plugins/tapi.c src/plugins/ed25519.c src/application/i18n.c $(shell pkg-config --libs $(PKGS) 2>/dev/null)
	$(ASAN_ENV) build/asan/test-plugins
	$(CC) $(ASAN_FLAGS) $(APP_CFLAGS) -DTCODE_VERSION='"$(VERSION)"' -o build/asan/test-update \
	  tests/test_update.c $(UPDATE_SRC) $(shell pkg-config --libs $(PKGS) 2>/dev/null)
	$(ASAN_ENV) build/asan/test-update
	$(CC) $(ASAN_FLAGS) $(APP_CFLAGS) -o build/asan/test-recovery \
	  tests/test_recovery.c src/editor/recovery.c src/application/i18n.c $(shell pkg-config --libs $(PKGS) 2>/dev/null)
	$(ASAN_ENV) build/asan/test-recovery
	$(CC) $(ASAN_FLAGS) -Isrc $(shell pkg-config --cflags json-glib-1.0 gio-2.0) -o build/asan/test-registry \
	  tests/test_registry.c src/plugins/registry.c src/plugins/tapi.c src/plugins/ed25519.c src/application/i18n.c \
	  $(shell pkg-config --libs json-glib-1.0 gio-2.0)
	$(ASAN_ENV) build/asan/test-registry

# The tests that show widgets (on Broadway or the display), under AddressSanitizer and UBSan too: use after
# free, out-of-bounds access and undefined behavior in the editor page, the language server client, the
# panels and a whole window. No leak check here: GTK, fontconfig and the GL drivers keep memory to the end
# on purpose (the leak tests compare the heap with mallinfo2 instead).
ASAN_GTK_DIR  := build/asan/gtk
ASAN_GTK_LIBS  = $(shell pkg-config --libs $(PKGS))
ASAN_GTK_ENV  := G_DEBUG=gc-friendly ASAN_OPTIONS=detect_leaks=0:abort_on_error=0 TEST_TIME_SCALE=4
ASAN_GTK_TESTS := editing lsp $(WINDOW_TESTS) scm files search-panel testing
# t-code finds styles/, snippets/ and desktop/ in its executable's parent folder (src/window/paths.c).
$(ASAN_GTK_DIR):
	mkdir -p $@
	for d in styles snippets desktop; do ln -sfn ../../$$d build/asan/$$d; done
$(ASAN_GTK_DIR)/test-editing: tests/test_editing.c tests/widgets.h tests/util.h tests/display.h $(PAGE_SRC) $(APP_HDR) | $(ASAN_GTK_DIR)
	$(CC) $(ASAN_FLAGS) $(APP_CFLAGS) -o $@ tests/test_editing.c $(ASAN_GTK_LIBS)
$(ASAN_GTK_DIR)/test-lsp: tests/test_lsp.c tests/widgets.h tests/fake_server.h tests/util.h $(PAGE_SRC) $(APP_HDR) | $(ASAN_GTK_DIR)
	$(CC) $(ASAN_FLAGS) $(APP_CFLAGS) -o $@ tests/test_lsp.c $(ASAN_GTK_LIBS)
ASAN_WINDOW_OBJ := $(patsubst build/test-obj/%,$(ASAN_GTK_DIR)/obj/%,$(WINDOW_OBJ))
$(ASAN_GTK_DIR)/obj/%.o: src/%.c build/license.h Makefile | $(ASAN_GTK_DIR)
	@mkdir -p $(dir $@)
	$(CC) $(ASAN_FLAGS) $(APP_CFLAGS) -DTCODE_VERSION='"$(VERSION)"' -MMD -MP -c -o $@ $<
$(ASAN_GTK_DIR)/obj/resources.o: build/resources.c | $(ASAN_GTK_DIR)
	@mkdir -p $(dir $@)
	$(CC) $(ASAN_FLAGS) $(APP_CFLAGS) -c -o $@ $<
-include $(ASAN_WINDOW_OBJ:.o=.d)
$(addprefix $(ASAN_GTK_DIR)/test-,$(WINDOW_TESTS)): $(ASAN_GTK_DIR)/test-window-%: tests/test_window_%.c $(WINDOW_TEST_HDR) $(APP_HDR) \
                                                   $(ASAN_WINDOW_OBJ)
	$(CC) $(ASAN_FLAGS) $(APP_CFLAGS) -DTCODE_VERSION='"$(VERSION)"' -o $@ $< $(ASAN_WINDOW_OBJ) $(ASAN_GTK_LIBS)
$(ASAN_GTK_DIR)/test-scm: tests/test_scm.c tests/widgets.h tests/util.h tests/display.h $(SCM_SRC) src/git/gitstatus.c src/git/repos.c src/git/vcs.c \
                          src/git/patch.c src/popups/contextmenu.c src/window/palette.c src/application/i18n.c $(APP_HDR) | $(ASAN_GTK_DIR)
	$(CC) $(ASAN_FLAGS) $(APP_CFLAGS) -o $@ tests/test_scm.c $(SCM_SRC) src/git/repos.c src/git/vcs.c src/git/patch.c \
	  src/popups/contextmenu.c src/window/palette.c src/application/i18n.c $(ASAN_GTK_LIBS)
$(ASAN_GTK_DIR)/test-files: tests/test_files.c tests/widgets.h tests/util.h $(wildcard src/files/*.c) src/git/vcs.c src/window/palette.c \
                            src/project/templates.c src/application/i18n.c build/resources.c $(APP_HDR) | $(ASAN_GTK_DIR)
	$(CC) $(ASAN_FLAGS) $(APP_CFLAGS) -o $@ tests/test_files.c $(FILES_GIO) src/git/vcs.c src/window/palette.c \
	  src/project/templates.c src/application/i18n.c build/resources.c $(ASAN_GTK_LIBS)
$(ASAN_GTK_DIR)/test-search-panel: tests/test_search_panel.c tests/util.h tests/widgets.h src/search/search.c src/search/searchmatch.c \
                                   src/window/palette.c src/popups/contextmenu.c src/application/i18n.c $(APP_HDR) | $(ASAN_GTK_DIR)
	$(CC) $(ASAN_FLAGS) $(APP_CFLAGS) -o $@ tests/test_search_panel.c src/search/search.c src/search/searchmatch.c \
	  src/window/palette.c src/popups/contextmenu.c src/application/i18n.c $(ASAN_GTK_LIBS)
$(ASAN_GTK_DIR)/test-testing: tests/test_testing.c tests/widgets.h tests/util.h $(TESTING_SRC) $(APP_HDR) | $(ASAN_GTK_DIR)
	$(CC) $(ASAN_FLAGS) $(APP_CFLAGS) -o $@ tests/test_testing.c $(TESTING_SRC) $(ASAN_GTK_LIBS)

$(addprefix $(ASAN_GTK_DIR)/test-,$(ASAN_GTK_TESTS)): | $(MO)
test-asan-gtk: $(addprefix $(ASAN_GTK_DIR)/test-,$(ASAN_GTK_TESTS))
	for t in $(ASAN_GTK_TESTS); do $(ASAN_GTK_ENV) $(ASAN_GTK_DIR)/test-$$t || exit 1; done

# Fuzzing (Linux, clang with libFuzzer): the code that reads what comes from outside, given bytes
# libFuzzer makes up, under AddressSanitizer and UBSan (tests/fuzz/: what each target tries and checks).
# make fuzz runs each target FUZZ_TIME seconds and lists the ones that failed; make fuzz-<target> runs
# one until stopped (Ctrl+C). What a target learns stays in build/fuzz/corpus-<target> for the next
# run; tests/fuzz/corpus/<target> has the examples it starts from. An input that fails is saved as
# build/fuzz/crash-* (or leak-*, timeout-*): build/fuzz/fuzz-<target> <that file> runs it again.
FUZZ_CC      ?= clang
FUZZ_TIME    ?= 60
FUZZ_FLAGS   := -g -O1 -fsanitize=fuzzer,address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer \
                -Wall -Wextra -std=c23 -Isrc -Itests
FUZZ_TARGETS := ed25519 sums version patch linediff searchmatch detect archive registry repos testlist lsp
# each target's t-code sources (fuzz_src), the other files it reads (fuzz_dep) and its pkg-config packages
fuzz_src_ed25519     := src/plugins/ed25519.c
fuzz_dep_ed25519     := tests/ed25519_sign.h
fuzz_src_sums        := src/update/install.c src/plugins/ed25519.c src/application/i18n.c
fuzz_pkg_sums        := gio-2.0 json-glib-1.0
fuzz_src_version     := $(fuzz_src_sums)
fuzz_pkg_version     := $(fuzz_pkg_sums)
fuzz_src_patch       := src/git/patch.c
fuzz_src_linediff    := src/git/linediff.c
fuzz_src_searchmatch := src/search/searchmatch.c
fuzz_src_detect      := src/editor/text/detect.c src/editor/text/indentconf.c src/editor/text/blocks.c
fuzz_src_archive     := src/plugins/registry.c src/plugins/tapi.c src/plugins/ed25519.c src/application/i18n.c
fuzz_pkg_archive     := gio-2.0 json-glib-1.0
fuzz_src_registry    := $(fuzz_src_archive)
fuzz_pkg_registry    := $(fuzz_pkg_archive)
fuzz_src_repos       := src/git/repos.c src/git/vcs.c
fuzz_src_testlist    := src/testing/frameworks.c src/testing/helpers.c
fuzz_pkg_testlist    := json-glib-1.0
fuzz_dep_lsp         := src/lsp/channel.c src/lsp/channel.h # included by the target
fuzz_pkg_lsp         := gio-2.0
define FUZZ_RULE
build/fuzz/fuzz-$(1): tests/fuzz/fuzz_$(1).c tests/fuzz/fuzz.h $$(fuzz_src_$(1)) $$(fuzz_dep_$(1))
	@mkdir -p build/fuzz
	$$(FUZZ_CC) $$(FUZZ_FLAGS) -o $$@ tests/fuzz/fuzz_$(1).c $$(fuzz_src_$(1)) \
	  $$(shell pkg-config --cflags --libs $$(or $$(fuzz_pkg_$(1)),glib-2.0))
endef
$(foreach t,$(FUZZ_TARGETS),$(eval $(call FUZZ_RULE,$(t))))

# one target's run: what it learnt before, then the examples; -timeout: one input taking that long fails
FUZZ_RUN = mkdir -p build/fuzz/corpus-$(1); ASAN_OPTIONS=detect_leaks=1 build/fuzz/fuzz-$(1) -artifact_prefix=build/fuzz/ \
           -timeout=20 $(2) build/fuzz/corpus-$(1) $$(test -d tests/fuzz/corpus/$(1) && echo tests/fuzz/corpus/$(1))
fuzz: $(addprefix build/fuzz/fuzz-,$(FUZZ_TARGETS))
	@rm -f build/fuzz/failed
	for t in $(FUZZ_TARGETS); do echo "fuzz-$$t ($(FUZZ_TIME) s)"; \
	  { $(call FUZZ_RUN,$$t,-max_total_time=$(FUZZ_TIME) -print_final_stats=1); } 2> build/fuzz/$$t.log || \
	  { tail -40 build/fuzz/$$t.log; echo "fuzz-$$t" >> build/fuzz/failed; }; \
	  grep -E "^stat::number_of_executed_units|^stat::peak_rss" build/fuzz/$$t.log | tr '\n' ' '; echo; done
	@if [ -s build/fuzz/failed ]; then echo "Failed:"; sed 's/^/  /' build/fuzz/failed; exit 1; fi; echo "No failures."
fuzz-%: build/fuzz/fuzz-%
	$(call FUZZ_RUN,$*,)

# System-wide install, used by the packages in packaging/ (install.sh installs into ~/.local).
install: build/t-code $(MO)
	install -Dm755 build/t-code $(DESTDIR)$(BINDIR)/t-code
	install -Dm644 styles/dark-classic.xml $(DESTDIR)$(DATADIR)/t-code/styles/dark-classic.xml
	install -d $(DESTDIR)$(DATADIR)/t-code/snippets
	install -m644 snippets/*.snippets $(DESTDIR)$(DATADIR)/t-code/snippets/
	install -Dm644 desktop/io.github.suacayipkisi.tcode.svg \
	  $(DESTDIR)$(DATADIR)/icons/hicolor/scalable/apps/io.github.suacayipkisi.tcode.svg
	install -d $(DESTDIR)$(DATADIR)/applications
	sed 's|@BIN@|$(BINDIR)/t-code|' desktop/io.github.suacayipkisi.tcode.desktop.in \
	  > $(DESTDIR)$(DATADIR)/applications/io.github.suacayipkisi.tcode.desktop
	chmod 644 $(DESTDIR)$(DATADIR)/applications/io.github.suacayipkisi.tcode.desktop
	install -Dm644 desktop/io.github.suacayipkisi.tcode.metainfo.xml \
	  $(DESTDIR)$(DATADIR)/metainfo/io.github.suacayipkisi.tcode.metainfo.xml
	install -Dm644 docs/t-code.1 $(DESTDIR)$(DATADIR)/man/man1/t-code.1
	for f in $(MO); do l=$${f#build/locale/}; l=$${l%%/*}; install -Dm644 $$f \
	  $(DESTDIR)$(DATADIR)/locale/$$l/LC_MESSAGES/t-code.mo; done

# One plugin of plugins/builtin into $(DATADIR)/t-code/plugins/<id>, without its tests: the separate
# packages t-code-matlab and t-code-octave (make install-plugin PLUGIN=matlab).
install-plugin:
	test -f plugins/builtin/$(PLUGIN)/plugin.json
	install -d $(DESTDIR)$(DATADIR)/t-code/plugins/$(PLUGIN)
	for f in plugins/builtin/$(PLUGIN)/*; do \
	  case "$${f##*/}" in test_*|__pycache__) continue ;; esac; \
	  if [ -x "$$f" ]; then mode=755; else mode=644; fi; \
	  install -m$$mode "$$f" $(DESTDIR)$(DATADIR)/t-code/plugins/$(PLUGIN)/; \
	done

build:
	mkdir -p build

clean:
	rm -rf build

.PHONY: all clean test test-asan test-asan-gtk test-scenarios test-big lint-tests fuzz install install-plugin FORCE

/*
 * The Source Control panel, a tab next to the file manager (Ctrl+Shift+G):
 *   a commit message and Commit / Pull / Push buttons (message.c, branches.c)
 *   Staged Changes and Changes: click a file to see its changes side by side; + stages, − unstages,
 *     ↶ discards (after asking) (changes.c, staging.c)
 *   Commits (commits.c)
 * Above them, when the project holds more than one repository (clones nested in it, also in ignored
 * folders, but not submodules),
 * Repositories: a click on one shows it in the rest of the panel.
 * This file holds its state, builds it and fills it from the git status that gitstatus.c runs
 * anyway (scm_update); git commands run in the background (gitrun.c), and the git directory monitor
 * in gitstatus.c refreshes everything afterwards.
 */
#include "git/scm/scm.h"

#include "application/i18n.h"

#include "git/gitstatus.h"
#include "git/scm/state.h"
#include "popups/contextmenu.h"
#include "window/palette.h"
#include "window/theme.h"

#include <stdarg.h>
#include <string.h>

ScmState scm = { .recalled = -1 };

static const char *const css =
    ".tcode-scm { background: var(--tc-panel); }"
    ".tcode-scm textview, .tcode-scm textview text { background: var(--tc-input); color: var(--tc-fg); }"
    ".tcode-scm .message { padding: 4px; background: var(--tc-input); }"
    ".tcode-scm .message { border: 1px solid var(--tc-border-strong); margin: 0 8px; }"
    ".tcode-scm .message:focus-within { border-color: var(--tc-accent); }"
    ".tcode-scm .placeholder { color: var(--tc-fg-faint); margin: 4px; }"
    ".tcode-scm .actions { margin: 8px; }"
    ".tcode-scm .actions button { min-height: 24px; padding: 0 8px; }"
    ".tcode-scm .actions button.image-button { min-width: 0; padding: 0 8px; }"
    ".tcode-scm .primary { background: var(--tc-accent); color: var(--tc-accent-fg); }"
    ".tcode-scm .primary:hover { background: var(--tc-accent-hover); }"
    ".tcode-scm .note { color: var(--tc-fg-dim); font-size: 0.85em; margin: 0 8px 4px; }"
    ".tcode-scm .note.error { color: var(--tc-error); }"
    ".tcode-scm .section { font-size: 0.85em; font-weight: bold; color: var(--tc-fg); padding: 4px 8px 4px 4px; }"
    ".tcode-scm .section .chevron { -gtk-icon-size: 12px; margin-right: 4px; color: var(--tc-fg); }"
    ".tcode-scm list, .tcode-scm listview { background: transparent; }"
    ".tcode-scm row { padding: 0 8px 0 20px; margin: 0 4px; min-height: 22px; border-radius: 4px; color: var(--tc-fg); }"
    ".tcode-scm listview > row { padding: 0 8px 0 4px; }"
    ".tcode-scm .change-row { padding-left: 16px; }"
    ".tcode-scm row:hover { background: var(--tc-hover); }"
    ".tcode-scm row:selected { background: var(--tc-selection); }"
    ".tcode-scm row .dim { color: var(--tc-fg-faint); font-size: 0.85em; }"
    ".tcode-scm button.tool { min-height: 0; min-width: 0; padding: 0 5px; opacity: 0; }"
    ".tcode-scm row:hover button.tool, .tcode-scm .section:hover button.tool { opacity: 1; }"
    ".tcode-scm button.open { min-height: 0; padding: 0; background: none; box-shadow: none; }"
    ".tcode-scm .code { font-family: 'Cascadia Code', monospace; font-weight: bold; min-width: 14px; }"
    ".tcode-scm .code-M { color: var(--tc-git-modified); } .tcode-scm .code-A, .tcode-scm .code-U { color: var(--tc-git-untracked); }"
    ".tcode-scm .code-D { color: var(--tc-git-deleted); } .tcode-scm .code-R, .tcode-scm .code-C { color: var(--tc-git-untracked); }"
    ".tcode-scm .code-x { color: var(--tc-git-conflict); }"
    ".tcode-scm .file-row { padding-left: 36px; }"
    ".tcode-scm .repo-row { padding-left: 8px; }"
    ".tcode-scm .repo-row.current { background: var(--tc-selection); }"
    ".tcode-scm .repo-row .count { color: var(--tc-fg-dim); font-size: 0.85em; }";

/* Frees one entry of scm.staged / scm.changes. */
static void change_free(Change *c)
{
  g_free(c->path);
  g_free(c->old_path);
  g_free(c);
}

/* The line under the buttons: the last result ("Committed") or error (in red); NULL hides it. */
void scm_set_note(const char *text, gboolean error)
{
  if (error && text && *text)
    g_warning("%s", text);
  gtk_label_set_text(scm.note, text ? text : "");
  gtk_widget_set_visible(GTK_WIDGET(scm.note), text && *text);
  if (error)
    gtk_widget_add_css_class(GTK_WIDGET(scm.note), "error");
  else
    gtk_widget_remove_css_class(GTK_WIDGET(scm.note), "error");
}

/* Status ------------------------------------------------------------------------------------- */

static void add_change(GPtrArray *list, const char *path, const char *old_path, char code)
{
  Change *c = g_new0(Change, 1);

  c->path = g_strdup(path);
  c->old_path = g_strdup(old_path);
  c->code = code;
  g_ptr_array_add(list, c);
}

/* Whether two lists of changes say the same. */
static gboolean same_changes(GPtrArray *a, GPtrArray *b)
{
  if (a->len != b->len)
    return FALSE;
  for (guint i = 0; i < a->len; i++) {
    const Change *x = a->pdata[i], *y = b->pdata[i];
    if (x->code != y->code || strcmp(x->path, y->path) != 0 || g_strcmp0(x->old_path, y->old_path) != 0)
      return FALSE;
  }
  return TRUE;
}

/* Sorts changes by path. */
static int compare_changes(gconstpointer a, gconstpointer b)
{
  return g_strcmp0((*(Change **)a)->path, (*(Change **)b)->path);
}

/* Narrower than this, the panel shows Pull and Push as arrows (their words in the tooltips), so the
 * row keeps "✓ Commit" readable. */
#define NARROW_WIDTH 210

static void word_or_arrow(GtkWidget *button, const char *text, const char *icon, const char *tip)
{
  char *tooltip = g_strdup_printf("%s: %s", text, tip);

  if (scm.narrow) {
    gtk_button_set_icon_name(GTK_BUTTON(button), icon);
    gtk_widget_set_tooltip_text(button, tooltip);
  } else {
    gtk_button_set_label(GTK_BUTTON(button), text);
    label_shrinks(button); /* set_label takes it back */
    gtk_widget_set_tooltip_text(button, tip);
  }
  g_free(tooltip);
}

static void show_pull_push(void)
{
  word_or_arrow(scm.pull, scm.pull_text ? scm.pull_text : _("Pull"), "tcode-arrow-down-symbolic",
                _("Pull the remote's commits (git pull: merge or rebase as you set it up)"));
  word_or_arrow(scm.push, scm.push_text ? scm.push_text : _("Push"), "tcode-arrow-up-symbolic",
                _("Push the commits to the remote"));
}

static gboolean relabel(gpointer data G_GNUC_UNUSED)
{
  if (scm.push)
    show_pull_push();
  return G_SOURCE_REMOVE;
}

/* The panel's width changed (its scrolled window's page): words or arrows, in an idle (not while
 * GTK lays it out). */
static void on_panel_width(GtkAdjustment *width, gpointer data G_GNUC_UNUSED)
{
  gboolean narrow = gtk_adjustment_get_page_size(width) > 0 && gtk_adjustment_get_page_size(width) < NARROW_WIDTH;

  if (narrow != scm.narrow) {
    scm.narrow = narrow;
    g_idle_add(relabel, NULL);
  }
}

/* The buttons' labels: "Publish Branch" / "Push ↑2 ↓1", and "Commit All" when nothing is staged. */
static void update_buttons(void)
{
  char *text;

  if (scm_kind() != VCS_GIT)
    text = g_strdup(_("Push"));
  else if (!scm.upstream)
    text = g_strdup(_("Publish Branch"));
  else if (scm.behind)
    text = g_strdup_printf("Push ↑%d ↓%d", scm.ahead, scm.behind);
  else if (scm.ahead)
    text = g_strdup_printf("Push ↑%d", scm.ahead);
  else
    text = g_strdup(_("Push"));
  g_free(scm.push_text);
  scm.push_text = text;
  show_pull_push();
  gtk_button_set_label(GTK_BUTTON(scm.commit),
                       scm.staged->len == 0 && scm.changes->len > 0 ? _("✓ Commit All") : _("✓ Commit"));
  label_shrinks(scm.commit); /* set_label takes it back */
}

/* Takes the output of "git status --porcelain=v2 --branch -z --untracked-files=all" (NULL: not a
 * repository, or git failed). */
static void show_changes(App *t, gboolean refill);

void scm_update(App *t, const char *out, gsize size)
{
  char *head = NULL;
  GPtrArray *staged, *changes;

  if (!scm.app || t->closing)
    return;
  staged = g_ptr_array_new_with_free_func((GDestroyNotify)change_free);
  changes = g_ptr_array_new_with_free_func((GDestroyNotify)change_free);
  g_clear_pointer(&scm.upstream, g_free);
  scm.ahead = scm.behind = 0;
  scm.initial = FALSE;

  for (const char *p = out, *end = out + size; out && p < end;) {
    const char *nul = memchr(p, '\0', end - p);
    gsize len = (nul ? nul : end) - p;
    char *record = g_strndup(p, len);
    p += len + 1;

    if (g_str_has_prefix(record, "# branch.oid ")) {
      head = g_strdup(record + 13);
      scm.initial = strcmp(head, "(initial)") == 0;
    } else if (g_str_has_prefix(record, "# branch.upstream ")) {
      scm.upstream = g_strdup(record + 18);
    } else if (g_str_has_prefix(record, "# branch.ab ")) {
      sscanf(record + 12, "+%d -%d", &scm.ahead, &scm.behind);
    } else if (record[0] == '?' && len > 2 && record[len - 1] != '/') { /* "dir/": a nested repository */
      add_change(changes, record + 2, NULL, 'U');
    } else if ((record[0] == '1' || record[0] == '2' || record[0] == 'u') && len > 4) {
      /* "1 XY sub mH mI mW hH hI path", "2 ... Xscore path\0orig", "u XY sub m1 m2 m3 mW h1 h2 h3 path" */
      int skip = record[0] == '1' ? 8 : record[0] == '2' ? 9 : 10;
      char *path = record;
      for (int i = 0; i < skip && path; i++)
        path = strchr(path, ' ') ? strchr(path, ' ') + 1 : NULL;
      char *orig = NULL;
      if (record[0] == '2' && p < end) {
        const char *onul = memchr(p, '\0', end - p);
        gsize olen = (onul ? onul : end) - p;
        orig = g_strndup(p, olen);
        p += olen + 1;
      }
      if (path && record[0] == 'u') {
        add_change(changes, path, NULL, '!');
      } else if (path) {
        char x = record[2], y = record[3];
        if (x != '.')
          add_change(staged, path, orig, x == 'T' ? 'M' : x);
        if (y != '.') /* hg and svn: renames are unstaged too */
          add_change(changes, path, scm_kind() != VCS_GIT ? orig : NULL, y == 'T' ? 'M' : y);
      }
      g_free(orig);
    }
    g_free(record);
  }
  g_ptr_array_sort(staged, compare_changes);
  g_ptr_array_sort(changes, compare_changes);
  /* git status runs after each save and change on disk: with thousands of changed files the lists
   * are built again only when they differ (their rows point at the Changes they show). */
  GitRepo *shown = git_shown_repo(t);
  gboolean relabel = shown && shown->changelists_moved; /* svn: the rows' changelists differ */
  if (shown)
    shown->changelists_moved = FALSE;
  if (!relabel && same_changes(staged, scm.staged) && same_changes(changes, scm.changes)) {
    g_ptr_array_unref(staged);
    g_ptr_array_unref(changes);
    show_changes(t, FALSE);
  } else {
    GPtrArray *old_staged = scm.staged, *old_changes = scm.changes;
    scm.staged = staged;
    scm.changes = changes;
    show_changes(t, TRUE);
    g_ptr_array_unref(old_staged);
    g_ptr_array_unref(old_changes);
  }
  gtk_widget_set_sensitive(scm.commit, out != NULL);
  gtk_widget_set_sensitive(scm.push, out != NULL && !scm.initial);
  gtk_widget_set_sensitive(scm.pull, out != NULL && scm.upstream != NULL);
  /* svn commits go to the server: nothing to push, and Pull is svn update. */
  gtk_widget_set_visible(scm.push, scm_kind() != VCS_SVN);
  g_free(scm.pull_text);
  scm.pull_text = g_strdup(scm_kind() == VCS_SVN ? _("Update") : _("Pull"));
  show_pull_push();
  gtk_widget_set_visible(scm.init_box, !t->project.scm_top && git_repos()->len == 0);
  if (!out)
    scm_set_note(t->project.scm_top ? NULL : _("This folder is not in a repository."), FALSE);

  /* Commits are listed again after a commit, a checkout or another project; outside a
     * repository (no HEAD) and before the first commit there are none. */
  if (!head || scm.initial || g_strcmp0(head, scm.head) != 0) {
    g_free(scm.head);
    scm.head = head;
    scm_forget_history(); /* a commit of its own or a checkout: other earlier messages */
    scm.commits_stale = FALSE;
    if (head && !scm.initial && !scm_commits_shown())
      scm.commits_stale = TRUE; /* folded: no git log until it opens */
    else if (head && !scm.initial)
      commits_load();
    else
      context_menu_clear_list(scm.commits_list);
  } else {
    g_free(head);
  }
}

/* Fills the Staged Changes and Changes list (refill: rebuild its rows), the tab's badge, and the
 * buttons from scm.staged / scm.changes. */
static void show_changes(App *t, gboolean refill)
{
  char *title;

  if (refill)
    scm_rebuild_changes();
  update_buttons();
  /* The tab shows how many files changed. */
  title = scm.staged->len + scm.changes->len ? g_strdup_printf("SOURCE CONTROL  %u", scm.staged->len + scm.changes->len)
                                             : g_strdup("SOURCE CONTROL");
  gtk_stack_page_set_title(gtk_stack_get_page(t->dock.scm_stack, t->scm), title);
  g_free(title);
}

/* Repositories ------------------------------------------------------------------------------- */

/* A repository's name in the list: its path in the project ("libs/foo"), or its folder's name for the
 * project's own. */
static char *repo_name(App *t, const char *top)
{
  gsize len = strlen(t->project.root);

  if (strncmp(top, t->project.root, len) == 0 && top[len] == '/')
    return g_strdup(top + len + 1);
  return g_path_get_basename(top);
}

static void on_repo_activated(GtkListBox *list G_GNUC_UNUSED, GtkListBoxRow *row, gpointer data G_GNUC_UNUSED)
{
  git_select_repo(scm.app, g_object_get_data(G_OBJECT(row), "top"),
                  GPOINTER_TO_INT(g_object_get_data(G_OBJECT(row), "kind")));
}

void scm_repos_changed(App *t)
{
  const GPtrArray *repos = git_repos();

  if (!scm.app || t->closing)
    return;
  context_menu_clear_list(scm.repos_list);
  gtk_widget_set_visible(scm.repos_box, repos->len > 1);
  if (repos->len < 2)
    return;
  gboolean kinds = FALSE; /* not all git: each row says which it is */
  for (guint i = 0; i < repos->len; i++)
    kinds |= ((const GitRepo *)repos->pdata[i])->kind != VCS_GIT;
  for (guint i = 0; i < repos->len; i++) {
    const GitRepo *r = repos->pdata[i];
    GtkWidget *row = gtk_list_box_row_new(), *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    char *name = repo_name(t, r->top), *count = r->changes ? g_strdup_printf("%d", r->changes) : g_strdup("");
    GtkWidget *label = gtk_label_new(name), *branch = gtk_label_new(r->branch ? r->branch : "");
    GtkWidget *changes = gtk_label_new(count);

    gtk_label_set_xalign(GTK_LABEL(label), 0);
    gtk_label_set_ellipsize(GTK_LABEL(label), PANGO_ELLIPSIZE_START);
    gtk_widget_set_hexpand(label, TRUE);
    gtk_widget_add_css_class(branch, "dim");
    gtk_label_set_ellipsize(GTK_LABEL(branch), PANGO_ELLIPSIZE_END);
    gtk_label_set_max_width_chars(GTK_LABEL(branch), 18);
    gtk_widget_add_css_class(changes, "count");
    gtk_box_append(GTK_BOX(box), label);
    if (kinds) {
      GtkWidget *kind = gtk_label_new(vcs_title(r->kind));
      gtk_widget_add_css_class(kind, "dim");
      gtk_box_append(GTK_BOX(box), kind);
    }
    gtk_box_append(GTK_BOX(box), branch);
    gtk_box_append(GTK_BOX(box), changes);
    gtk_list_box_row_set_child(GTK_LIST_BOX_ROW(row), box);
    gtk_widget_add_css_class(row, "repo-row");
    if (g_strcmp0(r->top, t->project.scm_top) == 0 && r->kind == t->project.scm_kind)
      gtk_widget_add_css_class(row, "current");
    char *tip = g_strdup_printf("%s (%s)", r->top, vcs_title(r->kind));
    gtk_widget_set_tooltip_text(row, tip);
    g_free(tip);
    g_object_set_data_full(G_OBJECT(row), "top", g_strdup(r->top), g_free);
    g_object_set_data(G_OBJECT(row), "kind", GINT_TO_POINTER(r->kind));
    gtk_list_box_append(scm.repos_list, row);
    g_free(name);
    g_free(count);
  }
}

/* A new repository ---------------------------------------------------------------------------- */

/* The commands that make it, run one after another in the project folder. */
typedef struct {
  App *t;
  char *root;       /* the project they were asked for */
  GPtrArray *steps; /* GStrv each: the program and its arguments */
  guint next;
  char *done_note; /* shown when all worked, or NULL */
} InitRun;

static void init_run_free(InitRun *r)
{
  g_free(r->root);
  g_ptr_array_unref(r->steps);
  g_free(r->done_note);
  g_free(r);
}

static void init_next(InitRun *r);

static void on_init_step(GObject *source, GAsyncResult *result, gpointer data)
{
  InitRun *r = data;
  char *err = NULL;
  GError *error = NULL;
  gboolean ok = g_subprocess_communicate_utf8_finish(G_SUBPROCESS(source), result, NULL, &err, &error) &&
                g_subprocess_get_successful(G_SUBPROCESS(source));

  if (r->t->closing || g_strcmp0(r->root, r->t->project.root) != 0) { /* another project opened meanwhile */
    init_run_free(r);
  } else if (!ok) {
    scm_set_note(error ? error->message : err && *g_strstrip(err) ? err : _("Could not create the repository"), TRUE);
    init_run_free(r);
  } else {
    r->next++;
    init_next(r);
  }
  g_clear_error(&error);
  g_free(err);
}

/* Starts the next step; after the last one the repositories are looked for again. */
static void init_next(InitRun *r)
{
  if (r->next >= r->steps->len) {
    scm_set_note(r->done_note, FALSE);
    watch_git(r->t);
    init_run_free(r);
    return;
  }
  char **argv = r->steps->pdata[r->next];
  GError *error = NULL;
  GSubprocessLauncher *launcher =
      g_subprocess_launcher_new(G_SUBPROCESS_FLAGS_STDOUT_SILENCE | G_SUBPROCESS_FLAGS_STDERR_PIPE);
  GSubprocess *proc;

  g_subprocess_launcher_set_cwd(launcher, r->root);
  proc = g_subprocess_launcher_spawnv(launcher, (const char *const *)argv, &error);
  g_object_unref(launcher);
  if (!proc) {
    char *note = g_strdup_printf(_("%s is not installed (%s)."), argv[0], error->message);
    scm_set_note(note, TRUE);
    g_free(note);
    g_error_free(error);
    init_run_free(r);
    return;
  }
  g_subprocess_communicate_utf8_async(proc, NULL, NULL, on_init_step, r);
  g_object_unref(proc);
}

static void add_step(InitRun *r, ...)
{
  GPtrArray *argv = g_ptr_array_new();
  va_list ap;

  va_start(ap, r);
  for (const char *a; (a = va_arg(ap, const char *));)
    g_ptr_array_add(argv, g_strdup(a));
  va_end(ap);
  g_ptr_array_add(argv, NULL);
  g_ptr_array_add(r->steps, g_ptr_array_free(argv, FALSE));
}

/* A folder for a new local Subversion repository of the project: ~/.local/share/t-code/svn/<name>,
 * "<name>-2" and so on when that is taken. */
static char *local_svn_repository(const char *root)
{
  char *base = g_build_filename(g_get_user_data_dir(), "t-code", "svn", NULL);
  char *name = g_path_get_basename(root), *path = g_build_filename(base, name, NULL);

  for (int n = 2; g_file_test(path, G_FILE_TEST_EXISTS); n++) {
    char *numbered = g_strdup_printf("%s-%d", name, n);
    g_free(path);
    path = g_build_filename(base, numbered, NULL);
    g_free(numbered);
  }
  g_mkdir_with_parents(base, 0700);
  g_free(name);
  g_free(base);
  return path;
}

void scm_init_repository(VcsKind kind, const char *url)
{
  App *t = scm.app;
  InitRun *r = g_new0(InitRun, 1);
  g_autofree char *server = g_strstrip(g_strdup(url ? url : ""));

  r->t = t;
  r->root = g_strdup(t->project.root);
  r->steps = g_ptr_array_new_with_free_func((GDestroyNotify)g_strfreev);
  if (kind != VCS_SVN) {
    add_step(r, vcs_program(kind), "init", NULL);
  } else if (*server) {
    /* The folder becomes a working copy of the server's; its files stay (unknown until added). */
    add_step(r, "svn", "checkout", "--non-interactive", "--force", server, ".", NULL);
  } else {
    /* No server: a repository of its own in t-code's data folder, with the usual trunk. */
    char *repository = local_svn_repository(t->project.root);
    char *uri = g_filename_to_uri(repository, NULL, NULL), *trunk = g_strconcat(uri, "/trunk", NULL);
    add_step(r, "svnadmin", "create", repository, NULL);
    add_step(r, "svn", "mkdir", "--non-interactive", "-m", "Create trunk", trunk, NULL);
    add_step(r, "svn", "checkout", "--non-interactive", "--force", trunk, ".", NULL);
    r->done_note = g_strdup_printf(_("A local Subversion repository was made in %s."), repository);
    g_free(trunk);
    g_free(uri);
    g_free(repository);
  }
  scm_set_note(NULL, FALSE);
  init_next(r);
}

static VcsKind chosen_init_kind(void)
{
  static const VcsKind kinds[] = { VCS_GIT, VCS_HG, VCS_SVN };
  guint i = gtk_drop_down_get_selected(scm.init_kind);
  return i < G_N_ELEMENTS(kinds) ? kinds[i] : VCS_GIT;
}

static void on_init_clicked(void)
{
  scm_init_repository(chosen_init_kind(), gtk_editable_get_text(GTK_EDITABLE(scm.init_url)));
}

/* Subversion asks for a server's URL (empty: a local repository). */
static void on_init_kind_changed(void)
{
  gtk_widget_set_visible(scm.init_url, chosen_init_kind() == VCS_SVN);
}

/* "Initialize Repository" with Git, Mercurial or Subversion to choose, shown outside any repository. */
static GtkWidget *init_box(void)
{
  static const char *const kinds[] = { "Git", "Mercurial", "Subversion", NULL };
  GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
  GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
  GtkWidget *button = gtk_button_new_with_label(_("Initialize Repository"));

  scm.init_kind = GTK_DROP_DOWN(gtk_drop_down_new_from_strings(kinds));
  gtk_widget_set_tooltip_text(GTK_WIDGET(scm.init_kind), _("Which version control the new repository uses"));
  g_signal_connect_swapped(scm.init_kind, "notify::selected", G_CALLBACK(on_init_kind_changed), NULL);
  gtk_widget_add_css_class(button, "primary");
  gtk_widget_set_hexpand(button, TRUE);
  g_signal_connect_swapped(button, "clicked", G_CALLBACK(on_init_clicked), NULL);
  label_shrinks(button);
  gtk_box_append(GTK_BOX(row), button);
  gtk_box_append(GTK_BOX(row), GTK_WIDGET(scm.init_kind));
  gtk_box_append(GTK_BOX(box), row);
  scm.init_url = gtk_entry_new();
  gtk_entry_set_placeholder_text(GTK_ENTRY(scm.init_url), _("Server URL (empty: a local repository)"));
  gtk_widget_set_tooltip_text(scm.init_url, _("Check this folder out from a Subversion server (svn checkout), or "
                                              "leave it empty for a repository of its own on this computer"));
  g_signal_connect_swapped(scm.init_url, "activate", G_CALLBACK(on_init_clicked), NULL);
  gtk_widget_set_visible(scm.init_url, FALSE);
  gtk_box_append(GTK_BOX(box), scm.init_url);
  gtk_widget_add_css_class(box, "actions");
  gtk_widget_set_visible(box, FALSE);
  return box;
}

/* Building the panel ------------------------------------------------------------------------- */

static void on_keep_pressed(GtkGestureClick *gesture, int n_press, double x G_GNUC_UNUSED, double y, gpointer data)
{
  void (*kept)(GtkListBox *, GtkListBoxRow *) = data;
  GtkListBox *list = GTK_LIST_BOX(gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(gesture)));
  guint button = gtk_gesture_single_get_current_button(GTK_GESTURE_SINGLE(gesture));
  GtkListBoxRow *row = gtk_list_box_get_row_at_y(list, (int)y);

  if (row && ((button == GDK_BUTTON_PRIMARY && n_press == 2) || (button == GDK_BUTTON_MIDDLE && n_press == 1)))
    kept(list, row);
}

void scm_attach_keep(GtkListBox *list, void (*kept)(GtkListBox *list, GtkListBoxRow *row))
{
  GtkGesture *gesture = gtk_gesture_click_new();

  gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(gesture), 0);
  gtk_event_controller_set_propagation_phase(GTK_EVENT_CONTROLLER(gesture), GTK_PHASE_CAPTURE); /* before the list's */
  g_signal_connect(gesture, "pressed", G_CALLBACK(on_keep_pressed), kept);
  gtk_widget_add_controller(GTK_WIDGET(list), GTK_EVENT_CONTROLLER(gesture));
}

#define COMMITS_PX 260 /* Commits' first height: its header and about ten commits */

/* The divider's first place, once the panel has its height: Commits gets its height from the session
 * (at most three quarters) or COMMITS_PX (at most half), or its header only while it is folded (opening
 * it gives it that height). */
static void place_split(gpointer data G_GNUC_UNUSED)
{
  GtkWidget *list;
  int max;

  scm.split_idle = 0;
  if (!scm.split || !scm.commits_box)
    return;
  max = 0;
  g_object_get(scm.split, "max-position", &max, NULL);
  list = gtk_widget_get_next_sibling(gtk_widget_get_first_child(scm.commits_box));
  scm.split_pos = scm.commits_px > 0 ? MAX(max - scm.commits_px, max / 4) : MAX(max - COMMITS_PX, max / 2);
  gtk_paned_set_position(scm.split, gtk_widget_get_visible(list) ? scm.split_pos : 100000);
}

static void on_split_max(GObject *split, GParamSpec *spec G_GNUC_UNUSED, gpointer data G_GNUC_UNUSED)
{
  int max = 0;

  g_object_get(split, "max-position", &max, NULL);
  if (max <= COMMITS_PX / 2 || scm.split_placed)
    return;
  scm.split_placed = TRUE; /* the user's own place from here on */
  g_signal_handlers_disconnect_by_func(split, on_split_max, NULL);
  scm.split_idle = g_idle_add_once(place_split, NULL); /* not while GTK allocates */
}

int scm_commits_height(void)
{
  int max = 0, pos;

  if (!scm.split || !scm.split_placed || scm.split_idle)
    return scm.commits_px;
  g_object_get(scm.split, "max-position", &max, NULL);
  pos = scm_commits_shown() ? gtk_paned_get_position(scm.split) : scm.split_pos;
  return pos > 0 && pos < max ? max - pos : scm.commits_px;
}

void scm_set_commits_height(int px)
{
  scm.commits_px = MAX(px, 0);
  if (scm.split && scm.split_placed && !scm.split_idle)
    place_split(NULL); /* the panel has its height already */
}

/* A section opens or folds; Commits lists what it missed while folded. */
static void set_section_open(GtkWidget *box, gboolean open)
{
  GtkWidget *head = gtk_widget_get_first_child(box), *list = gtk_widget_get_next_sibling(head);

  if (box == scm.commits_box && scm.split) {
    if (!open && gtk_widget_get_visible(list)) {
      scm.split_pos = gtk_paned_get_position(scm.split);
      gtk_paned_set_position(scm.split, 100000); /* snap the folded header to the bottom */
    } else if (open && !gtk_widget_get_visible(list) && scm.split_pos > 0) {
      gtk_paned_set_position(scm.split, scm.split_pos);
    }
  }
  gtk_widget_set_visible(list, open);
  gtk_image_set_from_icon_name(GTK_IMAGE(gtk_widget_get_first_child(head)),
                               open ? "tcode-chevron-down-symbolic" : "tcode-chevron-right-symbolic");
  if (open && box == scm.commits_box && scm.commits_stale) {
    scm.commits_stale = FALSE;
    commits_load();
  }
}

/* A click on a section's heading (not on its buttons) opens or folds it. */
static void on_section_click(GtkGestureClick *click, int n G_GNUC_UNUSED, double x G_GNUC_UNUSED,
                             double y G_GNUC_UNUSED, GtkWidget *box)
{
  GtkWidget *list = gtk_widget_get_next_sibling(gtk_widget_get_first_child(box));

  gtk_gesture_set_state(GTK_GESTURE(click), GTK_EVENT_SEQUENCE_CLAIMED);
  set_section_open(box, !gtk_widget_get_visible(list));
}

gboolean scm_commits_shown(void)
{
  return !scm.commits_box ||
         gtk_widget_get_visible(gtk_widget_get_next_sibling(gtk_widget_get_first_child(scm.commits_box)));
}

void scm_show_commits(gboolean shown)
{
  if (scm.commits_box)
    set_section_open(scm.commits_box, shown);
}

/* A section heading (a fold arrow, the title, buttons on its right); the list goes below it in the
 * returned box. */
static GtkWidget *section(GtkLabel **title, const char *text, GtkListBox **list, GtkWidget *buttons[], int n)
{
  GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
  GtkWidget *head = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
  GtkWidget *label = gtk_label_new(text);
  GtkWidget *chevron = gtk_image_new_from_icon_name("tcode-chevron-down-symbolic");
  GtkGesture *click = gtk_gesture_click_new();

  gtk_widget_add_css_class(head, "section");
  gtk_widget_add_css_class(chevron, "chevron");
  gtk_box_append(GTK_BOX(head), chevron);
  g_signal_connect(click, "released", G_CALLBACK(on_section_click), box);
  gtk_widget_add_controller(head, GTK_EVENT_CONTROLLER(click));
  gtk_label_set_xalign(GTK_LABEL(label), 0);
  gtk_widget_set_hexpand(label, TRUE);
  gtk_box_append(GTK_BOX(head), label);
  for (int i = 0; i < n; i++)
    gtk_box_append(GTK_BOX(head), buttons[i]);
  gtk_box_append(GTK_BOX(box), head);
  *list = GTK_LIST_BOX(gtk_list_box_new());
  gtk_list_box_set_selection_mode(*list, GTK_SELECTION_NONE);
  gtk_box_append(GTK_BOX(box), GTK_WIDGET(*list));
  if (title)
    *title = GTK_LABEL(label);
  return box;
}

GtkWidget *scm_panel(App *t)
{
  GtkWidget *panel = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
  GtkWidget *top = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
  GtkWidget *scroll = gtk_scrolled_window_new();
  GtkWidget *commits_scroll = gtk_scrolled_window_new();
  GtkWidget *overlay = gtk_overlay_new();
  GtkWidget *actions = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
  GtkEventController *keys = gtk_event_controller_key_new();
  GtkWidget *refresh = scm_icon_button("tcode-refresh-symbolic", _("Refresh"));
  GtkWidget *commits_buttons[] = { refresh };
  GtkTextBuffer *buffer;

  palette_add_css(css);

  scm.app = t;
  g_queue_init(&scm.waiting);
  scm.staged = g_ptr_array_new_with_free_func((GDestroyNotify)change_free);
  scm.changes = g_ptr_array_new_with_free_func((GDestroyNotify)change_free);
  gtk_widget_add_css_class(panel, "tcode-scm");

  gtk_widget_set_margin_top(top, 8);

  scm.repos_box = section(NULL, _("REPOSITORIES"), &scm.repos_list, NULL, 0);
  gtk_widget_set_name(GTK_WIDGET(scm.repos_list), "repositories");
  gtk_list_box_set_activate_on_single_click(scm.repos_list, TRUE);
  g_signal_connect(scm.repos_list, "row-activated", G_CALLBACK(on_repo_activated), NULL);
  gtk_widget_set_visible(scm.repos_box, FALSE);
  gtk_box_append(GTK_BOX(top), scm.repos_box);

  /* The commit message, with a hint while it is empty. */
  scm.message = gtk_text_view_new();
  gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(scm.message), GTK_WRAP_WORD_CHAR);
  gtk_text_view_set_left_margin(GTK_TEXT_VIEW(scm.message), 6);
  gtk_text_view_set_top_margin(GTK_TEXT_VIEW(scm.message), 4);
  gtk_text_view_set_bottom_margin(GTK_TEXT_VIEW(scm.message), 4);
  gtk_widget_set_size_request(scm.message, -1, 56);
  buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(scm.message));
  g_signal_connect(buffer, "changed", G_CALLBACK(scm_on_message_changed), NULL);
  g_signal_connect(keys, "key-pressed", G_CALLBACK(scm_on_message_key), NULL);
  gtk_widget_add_controller(scm.message, keys);
  scm.placeholder = gtk_label_new(_("Message (Ctrl+Enter to commit)"));
  gtk_widget_add_css_class(scm.placeholder, "placeholder");
  gtk_label_set_ellipsize(GTK_LABEL(scm.placeholder), PANGO_ELLIPSIZE_END);
  gtk_widget_set_halign(scm.placeholder, GTK_ALIGN_START);
  gtk_widget_set_valign(scm.placeholder, GTK_ALIGN_START);
  gtk_widget_set_can_target(scm.placeholder, FALSE);
  gtk_overlay_set_child(GTK_OVERLAY(overlay), scm.message);
  gtk_overlay_add_overlay(GTK_OVERLAY(overlay), scm.placeholder);
  gtk_widget_add_css_class(overlay, "message");
  gtk_widget_set_overflow(overlay, GTK_OVERFLOW_HIDDEN); /* the text view inside follows its rounded corners */
  gtk_box_append(GTK_BOX(top), overlay);

  scm.commit = gtk_button_new_with_label(_("✓ Commit"));
  gtk_widget_add_css_class(scm.commit, "primary");
  gtk_widget_set_hexpand(scm.commit, TRUE);
  gtk_widget_set_tooltip_text(scm.commit, _("Commit the staged changes (all changes when none are staged)"));
  g_signal_connect_swapped(scm.commit, "clicked", G_CALLBACK(scm_commit), NULL);
  scm.push = gtk_button_new_with_label(_("Push"));
  gtk_widget_set_tooltip_text(scm.push, _("Push the commits to the remote"));
  g_signal_connect_swapped(scm.push, "clicked", G_CALLBACK(scm_push), NULL);
  scm.pull = gtk_button_new_with_label(_("Pull"));
  gtk_widget_set_tooltip_text(scm.pull, _("Pull the remote's commits (git pull: merge or rebase as you set it up)"));
  g_signal_connect_swapped(scm.pull, "clicked", G_CALLBACK(scm_pull), NULL);
  gtk_widget_add_css_class(actions, "actions");
  gtk_box_append(GTK_BOX(actions), scm.commit);
  gtk_box_append(GTK_BOX(actions), scm.pull);
  gtk_box_append(GTK_BOX(actions), scm.push);
  for (GtkWidget *b = gtk_widget_get_first_child(actions); b; b = gtk_widget_get_next_sibling(b))
    label_shrinks(b); /* a narrow side shortens them rather than cutting them off */
  gtk_box_append(GTK_BOX(top), actions);

  scm.init_box = init_box();
  gtk_box_append(GTK_BOX(top), scm.init_box);

  scm.note = GTK_LABEL(gtk_label_new(NULL));
  gtk_widget_add_css_class(GTK_WIDGET(scm.note), "note");
  gtk_label_set_wrap(scm.note, TRUE);
  gtk_label_set_xalign(scm.note, 0);
  gtk_label_set_selectable(scm.note, TRUE);
  gtk_widget_set_visible(GTK_WIDGET(scm.note), FALSE);
  gtk_box_append(GTK_BOX(top), GTK_WIDGET(scm.note));
  gtk_box_append(GTK_BOX(panel), top);

  /* Staged Changes and Changes over Commits, separated by a resizable divider. */
  GtkWidget *split = gtk_paned_new(GTK_ORIENTATION_VERTICAL);
  scm.split = GTK_PANED(split);
  g_object_add_weak_pointer(G_OBJECT(split), (gpointer *)&scm.split); /* NULL once the panel is gone */
  gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
  gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), scm_changes_view());
  g_signal_connect(gtk_scrolled_window_get_hadjustment(GTK_SCROLLED_WINDOW(scroll)), "changed",
                   G_CALLBACK(on_panel_width), NULL);
  gtk_paned_set_start_child(scm.split, scroll);
  gtk_paned_set_resize_start_child(scm.split, TRUE);
  gtk_paned_set_shrink_start_child(scm.split, TRUE);

  /* Commits: collapsible section below the divider with its own scroll. */
  g_signal_connect_swapped(refresh, "clicked", G_CALLBACK(refresh_branch), t);
  scm.commits_box = section(NULL, _("COMMITS"), &scm.commits_list, commits_buttons, 1);
  g_object_ref(scm.commits_list);
  gtk_box_remove(GTK_BOX(scm.commits_box), GTK_WIDGET(scm.commits_list));
  gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(commits_scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
  gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(commits_scroll), GTK_WIDGET(scm.commits_list));
  gtk_widget_set_vexpand(commits_scroll, TRUE);
  g_object_unref(scm.commits_list);
  gtk_box_append(GTK_BOX(scm.commits_box), commits_scroll);
  commits_attach();
  g_signal_connect(split, "notify::max-position", G_CALLBACK(on_split_max), NULL);
  gtk_paned_set_end_child(scm.split, scm.commits_box);
  gtk_paned_set_resize_end_child(scm.split, FALSE);
  gtk_paned_set_shrink_end_child(scm.split, TRUE);
  gtk_widget_set_vexpand(split, TRUE);
  gtk_box_append(GTK_BOX(panel), split);
  return panel;
}

/* Another project: nothing of the last one stays while git status runs for the new one, and its
 * commits are listed afresh. */
void scm_reset(void)
{
  g_clear_pointer(&scm.head, g_free);
  g_clear_pointer(&scm.open_commit, g_free);
  scm_forget_history();
  if (!scm.app)
    return;
  scm_set_note(NULL, FALSE);
  g_ptr_array_set_size(scm.staged, 0);
  g_ptr_array_set_size(scm.changes, 0);
  g_clear_pointer(&scm.upstream, g_free);
  scm.ahead = scm.behind = 0;
  scm.initial = FALSE;
  show_changes(scm.app, TRUE);
  context_menu_clear_list(scm.commits_list);
}

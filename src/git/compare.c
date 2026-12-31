/*
 * Comparing a file with an older version from git (or hg, svn: vcs.h), side by side in one tab:
 *   left   the working file; its gutter marks what changed since that version
 *   right  the old version, read-only; its gutter marks what changed since then
 * Ctrl+Alt+D compares with the last commit (HEAD); Ctrl+Alt+H lists the file's commits to pick
 * one. Closing the tab closes both; "Git: Stop Comparing" keeps the working file, its gutter
 * following HEAD again.
 */
#include "git/compare.h"

#include "application/i18n.h"
#include "editor/gutter/diffgutter.h"
#include "editor/editor.h"
#include "editor/editorview.h"
#include "editor/tabs.h"
#include "git/gitstatus.h"
#include "popups/picker.h"

#include <glib/gstdio.h>
#include <stdarg.h>
#include <string.h>

/* The file the comparison commands work on: the current editor's, or for an old version, the
 * working file it is compared with. */
const char *comparable_path(App *t)
{
  Tab *tab = current_tab(t);

  if (!tab || tab->kind != TAB_EDITOR)
    return NULL;
  return tab->compare.with ? tab->compare.with : tab->path;
}

/* A message box over the window ("No history", "Nothing to compare with"). */
static void show_message(App *t, const char *message, const char *detail)
{
  GtkAlertDialog *dialog = gtk_alert_dialog_new("%s", message);

  gtk_alert_dialog_set_detail(dialog, detail);
  gtk_alert_dialog_show(dialog, t->window);
  g_object_unref(dialog);
}

/* git in the background ---------------------------------------------------------------------- */

/* Called with each command's output in order (NULL: it failed, or was skipped). Not called once t-code
 * closes. */
typedef void (*GitDone)(App *t, char **outs, gpointer data);

typedef struct {
  App *t;
  guint left;  /* commands still running, and one more while they are started */
  guint count; /* outs' length */
  char **outs;
  GitDone done;
  gpointer data;
  GDestroyNotify free_data;
} GitRun;

/* One command of a GitRun: where its output goes. */
typedef struct {
  GitRun *run;
  guint index;
} GitCommand;

/* One command less to wait for; after the last one calls done and frees everything. */
static void git_run_step(GitRun *r)
{
  if (--r->left > 0)
    return;
  if (!r->t->closing)
    r->done(r->t, r->outs, r->data);
  if (r->free_data)
    r->free_data(r->data);
  for (guint i = 0; i < r->count; i++)
    g_free(r->outs[i]);
  g_free(r->outs);
  g_free(r);
}

static void on_git_out(GObject *source, GAsyncResult *result, gpointer data)
{
  GitCommand *command = data;
  char *out = NULL;

  if (g_subprocess_communicate_utf8_finish(G_SUBPROCESS(source), result, &out, NULL, NULL) &&
      g_subprocess_get_successful(G_SUBPROCESS(source)))
    command->run->outs[command->index] = g_steal_pointer(&out);
  g_free(out);
  git_run_step(command->run);
  g_free(command);
}

/* Starts kind's program with args in dir; its output becomes r's index-th. */
static void start_command(GitRun *r, VcsKind kind, const char *dir, const char *const *args, guint index)
{
  GPtrArray *argv = g_ptr_array_new();
  GSubprocessLauncher *launcher =
      g_subprocess_launcher_new(G_SUBPROCESS_FLAGS_STDOUT_PIPE | G_SUBPROCESS_FLAGS_STDERR_SILENCE);

  g_ptr_array_add(argv, (gpointer)vcs_program(kind));
  for (int i = 0; args[i]; i++)
    g_ptr_array_add(argv, (gpointer)args[i]);
  g_ptr_array_add(argv, NULL);
  g_subprocess_launcher_set_cwd(launcher, dir);
  g_subprocess_launcher_setenv(launcher, "HGPLAIN", "1", TRUE);
  GSubprocess *proc = g_subprocess_launcher_spawnv(launcher, (const char *const *)argv->pdata, NULL);
  g_object_unref(launcher);
  g_ptr_array_free(argv, TRUE);
  if (!proc)
    return;
  GitCommand *command = g_new(GitCommand, 1);
  *command = (GitCommand){ r, index };
  r->left++;
  g_subprocess_communicate_utf8_async(proc, NULL, NULL, on_git_out, command);
  g_object_unref(proc);
}

/* Runs kind's program (git, hg, svn) in dir with each NULL-ended argument list (an empty one is
 * skipped), without waiting for it: a long history or a big file never stops the window. They only read,
 * and run at the same time: on Windows starting a program alone takes about 0.1 s. Then done(t, outputs,
 * data), the outputs in the lists' order. The lists end with a NULL too. */
static void git_run(App *t, VcsKind kind, const char *dir, GitDone done, gpointer data, GDestroyNotify free_data, ...)
{
  GitRun *r = g_new0(GitRun, 1);
  va_list ap;

  r->t = t;
  r->left = 1; /* done only once all are started */
  r->done = done;
  r->data = data;
  r->free_data = free_data;
  va_start(ap, free_data);
  while (va_arg(ap, const char *const *))
    r->count++;
  va_end(ap);
  r->outs = g_new0(char *, r->count + 1);
  va_start(ap, free_data);
  for (guint i = 0; i < r->count; i++) {
    const char *const *args = va_arg(ap, const char *const *);
    if (args[0])
      start_command(r, kind, dir, args, i);
  }
  va_end(ap);
  git_run_step(r);
}

/* Comparing ---------------------------------------------------------------------------------- */

/* Where an old version of path goes under the temp folder's subfolder: by its place in the work
 * tree (or the project, or else by its full path), so two files with one name never share it. */
static char *temp_path(App *t, const char *folder, const char *path)
{
  GFile *top = g_file_new_for_path(t->project.repo_top ? t->project.repo_top : t->project.root),
        *file = g_file_new_for_path(path);
  char *relative = g_file_get_relative_path(top, file);
  char *result = g_build_filename(t->paths.temp, folder, relative ? relative : path, NULL);

  g_free(relative);
  g_object_unref(file);
  g_object_unref(top);
  return result;
}

/* Writes content to path, making its folders first. */
static void store(const char *path, const char *content)
{
  char *dir = g_path_get_dirname(path);

  g_mkdir_with_parents(dir, 0700);
  g_file_set_contents(path, content, -1, NULL);
  g_free(dir);
}

/* Writes content as the old version of path under the temp folder's subfolder; returns its path. */
static char *write_old_version(App *t, const char *path, const char *content, const char *folder)
{
  char *old_path = temp_path(t, folder, path);

  store(old_path, content);
  return old_path;
}

static void on_vscroll(GtkAdjustment *src, GtkScrollable *dst)
{
  GtkAdjustment *target = gtk_scrollable_get_vadjustment(dst);
  double val = gtk_adjustment_get_value(src);
  double diff = target ? gtk_adjustment_get_value(target) - val : 0.0;

  if (target && (diff > 0.5 || diff < -0.5))
    gtk_adjustment_set_value(target, val);
}

static void on_hscroll(GtkAdjustment *src, GtkScrollable *dst)
{
  GtkAdjustment *target = gtk_scrollable_get_hadjustment(dst);
  double val = gtk_adjustment_get_value(src);
  double diff = target ? gtk_adjustment_get_value(target) - val : 0.0;

  if (target && (diff > 0.5 || diff < -0.5))
    gtk_adjustment_set_value(target, val);
}

/* Once laid out, the right side starts where the left one is (it opens at the top). */
static void on_right_mapped(GtkWidget *right, GtkScrollable *left)
{
  GtkAdjustment *from = gtk_scrollable_get_vadjustment(left);

  g_signal_handlers_disconnect_by_func(right, on_right_mapped, left);
  if (from)
    on_vscroll(from, GTK_SCROLLABLE(right));
}

void sync_scroll(Tab *left, Tab *right)
{
  GtkScrollable *a = GTK_SCROLLABLE(left->source), *b = GTK_SCROLLABLE(right->source);

  g_signal_connect_object(right->source, "map", G_CALLBACK(on_right_mapped), a, G_CONNECT_AFTER);
  g_signal_connect_object(gtk_scrollable_get_vadjustment(a), "value-changed", G_CALLBACK(on_vscroll), b, 0);
  g_signal_connect_object(gtk_scrollable_get_vadjustment(b), "value-changed", G_CALLBACK(on_vscroll), a, 0);
  g_signal_connect_object(gtk_scrollable_get_hadjustment(a), "value-changed", G_CALLBACK(on_hscroll), b, 0);
  g_signal_connect_object(gtk_scrollable_get_hadjustment(b), "value-changed", G_CALLBACK(on_hscroll), a, 0);
}

void unsync_scroll(Tab *left)
{
  Tab *sides[] = { left, left->compare.old_side };

  for (gsize i = 0; i < G_N_ELEMENTS(sides); i++) {
    if (!sides[i] || !sides[i]->source)
      continue;
    GtkAdjustment *adjustments[] = { gtk_scrollable_get_vadjustment(GTK_SCROLLABLE(sides[i]->source)),
                                     gtk_scrollable_get_hadjustment(GTK_SCROLLABLE(sides[i]->source)) };
    for (gsize k = 0; k < G_N_ELEMENTS(adjustments); k++) {
      if (!adjustments[k])
        continue;
      g_signal_handlers_disconnect_matched(adjustments[k], G_SIGNAL_MATCH_FUNC, 0, 0, NULL, on_vscroll, NULL);
      g_signal_handlers_disconnect_matched(adjustments[k], G_SIGNAL_MATCH_FUNC, 0, 0, NULL, on_hscroll, NULL);
    }
  }
}

/* Opens path (an old version, read-only) in a tab of the active group titled "name @ label", compared
 * with working; a tab showing it already goes first (the file may have been written again). */
static Tab *open_version(App *t, const char *path, const char *label, const char *working)
{
  char *name = g_path_get_basename(working);
  Tab *tab;

  for (int i = tab_count(t) - 1; i >= 0; i--) {
    Tab *other = tab_nth(t, i);
    if (g_strcmp0(other->path, path) == 0 ||
        (other->compare.old_side && g_strcmp0(other->compare.old_side->path, path) == 0))
      remove_tab(other); /* old versions: nothing to save */
  }
  tab = open_editor(t, path, 0, 0, TRUE);
  tab->compare.title = g_strdup_printf("%s @ %s", name, label);
  tab->compare.with = g_strdup(working);
  update_tab_label(tab);
  g_free(name);
  return tab;
}

/* left and right in one tab, each gutter marking what differs from the other, scrolling together. */
static void show_side_by_side(Tab *left, Tab *right)
{
  join_tabs(left, right);
  diff_gutter_pair(left, right);
  sync_scroll(left, right);
  select_tab(left);
}

/* Where a comparison goes ---------------------------------------------------------------------- */

/* Taken by the next comparison asked for (compare_next_temporary). */
static gboolean next_temporary;

/* Where an asked comparison goes once the repository answers. key names the comparison: a tab showing
 * it carries the key, and so do the other requests for it on their way. */
typedef struct {
  char *key;
  gboolean replace;   /* takes the place of the group's temporary tab */
  gboolean temporary; /* and is temporary itself (FALSE once asked for kept on its way) */
  gboolean skip;      /* asked temporary while a kept one was on its way: that one shows it */
} Placing;

static GPtrArray *placings; /* those on their way */

void compare_next_temporary(void)
{
  next_temporary = TRUE;
}

/* A comparison asked for now, temporary when compare_next_temporary() said so. Asked kept while the
 * same one is on its way to a temporary tab (a double click's first click), that one opens kept too;
 * asked temporary while a kept one is on its way, it leaves it to that one. */
static Placing *placing_new(char *key)
{
  Placing *pl = g_new0(Placing, 1);

  pl->key = key;
  pl->replace = pl->temporary = next_temporary;
  next_temporary = FALSE;
  if (!placings)
    placings = g_ptr_array_new();
  for (guint i = 0; i < placings->len; i++) {
    Placing *other = placings->pdata[i];
    if (strcmp(other->key, key) != 0 || other->skip)
      continue;
    if (!pl->temporary)
      other->temporary = FALSE;
    else if (!other->temporary)
      pl->skip = TRUE;
  }
  g_ptr_array_add(placings, pl);
  return pl;
}

gboolean compare_busy(void)
{
  return placings && placings->len > 0;
}

static void placing_free(Placing *pl)
{
  if (!pl)
    return;
  g_ptr_array_remove_fast(placings, pl);
  g_free(pl->key);
  g_free(pl);
}

static const char *tab_key(Tab *tab)
{
  return tab->source ? g_object_get_data(G_OBJECT(tab->source), "t-code-compare-key") : NULL;
}

/* Before the tabs open: FALSE when nothing is to open (a kept tab shows it already: it is shown);
 * else the group's temporary tab goes when this one takes its place, its position in *position. */
static gboolean placing_begin(App *t, Placing *pl, int *position)
{
  *position = -1;
  if (!pl)
    return TRUE;
  if (pl->skip)
    return FALSE;
  for (int i = 0; pl->temporary && i < tab_count(t); i++) {
    Tab *tab = tab_nth(t, i);
    if (!tab->temporary && g_strcmp0(tab_key(tab), pl->key) == 0) {
      select_tab(tab);
      return FALSE;
    }
  }
  GtkNotebook *group = t->editors.active;
  Tab *old = pl->replace ? temporary_tab(t, group) : NULL;
  if (old) { /* replaced, in its place */
    *position = tab_position(old);
    remove_tab(old); /* with its other side */
    t->editors.active = group;
  }
  return TRUE;
}

/* shown (the tab holding both sides) opened: temporary or kept, in the old one's place. */
static void placing_end(Placing *pl, Tab *shown, int position)
{
  if (!pl || !shown)
    return;
  shown->temporary = pl->temporary;
  if (shown->source)
    g_object_set_data_full(G_OBJECT(shown->source), "t-code-compare-key", g_strdup(pl->key), g_free);
  update_tab_label(shown);
  if (position >= 0)
    set_tab_position(shown, position);
}

/* The working file as it is now (its tab's text, unsaved edits included, else the file on disk) next
 * to old_path, both read-only in a tab of their own ("name @ Working ↔ label"): the file's own tab
 * stays as it is. */
static void compare_working(App *t, const char *path, const char *old_path, const char *label, Placing *pl)
{
  Tab *work = find_tab(t, TAB_EDITOR, path), *left, *right;
  char *content = NULL, *working_path;
  int position;

  if (work && !work->view->loading) {
    GtkTextIter start, end;
    gtk_text_buffer_get_bounds(GTK_TEXT_BUFFER(work->buffer), &start, &end);
    content = gtk_text_buffer_get_text(GTK_TEXT_BUFFER(work->buffer), &start, &end, FALSE);
  } else if (!g_file_get_contents(path, &content, NULL, NULL)) {
    show_message(t, _("Nothing to compare"), _("The file is no longer on disk."));
    return;
  }
  tabs_hold(t);
  if (!placing_begin(t, pl, &position)) {
    tabs_release(t);
    g_free(content);
    return;
  }
  working_path = write_old_version(t, path, content, "working");
  left = open_version(t, working_path, C_("version", "Working"), path);
  right = open_version(t, old_path, label, path);
  diff_gutter_compare_file(left, old_path);
  diff_gutter_compare_file(right, working_path);
  show_side_by_side(left, right);
  placing_end(pl, left, position);
  tabs_release(t);
  g_free(working_path);
  g_free(content);
}

/* What compare_with() asked about: the file, its repository's kind and the version. */
typedef struct {
  char *path, *rev; /* rev NULL: the index */
  VcsKind kind;
  Placing *placing;
} Asked;

static void asked_free(Asked *a)
{
  placing_free(a->placing);
  g_free(a->path);
  g_free(a->rev);
  g_free(a);
}

static Asked *asked_new(const char *path, const char *rev)
{
  Asked *a = g_new0(Asked, 1);

  a->path = g_strdup(path);
  a->rev = g_strdup(rev);
  a->placing = placing_new(g_strdup_printf("w\x1f%s\x1f%s", path, rev ? rev : ":index"));
  return a;
}

/* The repository answered compare_with(): outs = { the commit (svn: the revision, or that it exists),
 * the file in it }. */
static void compared_with(App *t, char **outs, gpointer data)
{
  const Asked *asked = data;
  const char *path = asked->path;
  char *name = g_path_get_basename(path);

  if (!outs[0]) {
    show_message(t, _("No history"), _("This file is not in a repository with commits."));
  } else {
    /* svn names a version by its number (r5); hg's short hash has 12 characters, git's 7. */
    char *commit = asked->kind == VCS_SVN && g_strcmp0(asked->rev, "HEAD") != 0 ? g_strdup(asked->rev)
                                                                                : g_strdup(g_strstrip(outs[0]));
    char *short_commit = asked->kind == VCS_SVN  ? g_strconcat("r", commit, NULL)
                         : asked->kind == VCS_HG ? g_strndup(commit, 12)
                                                 : g_strndup(commit, 7);
    if (!outs[1]) {
      char *detail = g_strdup_printf(_("%s is not in commit %s (it may be new)."), name, short_commit);
      show_message(t, _("Nothing to compare with"), detail);
      g_free(detail);
    } else {
      char *old_path = write_old_version(t, path, outs[1], short_commit);
      compare_working(t, path, old_path, short_commit, asked->placing);
      g_free(old_path);
    }
    g_free(short_commit);
    g_free(commit);
  }
  g_free(name);
}

/* path next to its version in rev (a commit, "HEAD"): compare_with_head() and the File History
 * picker. */
static void compare_with(App *t, const char *path, const char *rev)
{
  char *dir = g_path_get_dirname(path);
  char *name = g_path_get_basename(path);
  Asked *asked = asked_new(path, rev);

  asked->kind = vcs_kind_of(dir, NULL);
  if (asked->kind == VCS_NONE)
    asked->kind = VCS_GIT; /* git says there is no repository */
  char **id = vcs_id_args(asked->kind, rev, FALSE, name), **cat = vcs_cat_args(asked->kind, rev, name, NULL);
  git_run(t, asked->kind, dir, compared_with, asked, (GDestroyNotify)asked_free, id, cat, NULL);
  g_strfreev(cat);
  g_strfreev(id);
  g_free(name);
  g_free(dir);
}

void compare_with_head(App *t, const char *path)
{
  compare_with(t, path, "HEAD");
}

/* git answered compare_with_index(): outs = { the staged file }. */
static void compared_with_index(App *t, char **outs, gpointer data)
{
  const Asked *asked = data;
  const char *path = asked->path;

  if (outs[0]) {
    char *old_path = write_old_version(t, path, outs[0], "index");
    compare_working(t, path, old_path, "Index", asked->placing);
    g_free(old_path);
  } else {
    show_message(t, _("Nothing to compare with"), _("This file is not staged."));
  }
}

/* The working file next to its staged version (the index): what is not staged yet. */
void compare_with_index(App *t, const char *path)
{
  char *dir = g_path_get_dirname(path);
  char *name = g_path_get_basename(path);
  char *spec = g_strconcat(":./", name, NULL);

  git_run(t, VCS_GIT, dir, compared_with_index, asked_new(path, NULL), (GDestroyNotify)asked_free,
          (const char *const[]){ "show", spec, NULL }, NULL);
  g_free(spec);
  g_free(name);
  g_free(dir);
}

void compare_with_disk(App *t, const char *path)
{
  char *content = NULL;

  if (!g_file_get_contents(path, &content, NULL, NULL)) {
    show_message(t, _("Nothing to compare with"), _("The file is no longer on disk."));
    return;
  }
  char *old_path = write_old_version(t, path, content, "disk");
  next_temporary = FALSE; /* shown at once: always kept */
  compare_working(t, path, old_path, C_("version", "Disk"), NULL);
  g_free(old_path);
  g_free(content);
}

/* Two versions from git ---------------------------------------------------------------------- */

/* One side of compare_revisions(): rel (relative to the work tree top) in rev (INDEX_REV: as staged). */
typedef struct {
  char *rev, *rel; /* NULL: the side is missing */
} Side;

typedef struct {
  char *top; /* the work tree it was asked in */
  VcsKind kind;
  Side old, new;
  Placing *placing;
} Revisions;

static void revisions_free(gpointer data)
{
  Revisions *r = data;

  placing_free(r->placing);
  g_free(r->top);
  g_free(r->old.rev);
  g_free(r->old.rel);
  g_free(r->new.rev);
  g_free(r->new.rel);
  g_free(r);
}

/* Writes side's file from git's outs = { short commit, content } under the temp folder; returns its
 * path, and the short commit (or "Index") in *label. NULL when the repository has no such version. */
static char *write_revision(App *t, VcsKind kind, const Side *side, char **outs, char **label)
{
  gboolean index = side->rev && strcmp(side->rev, INDEX_REV) == 0;
  char *path;

  if (!side->rev || !outs[1] || (!index && !outs[0] && kind != VCS_SVN))
    return NULL;
  if (kind == VCS_SVN) { /* r5: the revision is its own name */
    char *rev = vcs_rev(kind, side->rev);
    *label = g_strconcat("r", rev, NULL);
    g_free(rev);
  } else {
    *label = index ? g_strdup("Index") : g_strdup(g_strstrip(outs[0]));
  }
  path = g_build_filename(t->paths.temp, index ? "index" : *label, side->rel, NULL);
  store(path, outs[1]);
  return path;
}

/* The two commands that read one side (its short name, its file), NULL when it is missing; svn
 * needs no command for the name. */
static void side_commands(VcsKind kind, const char *url, const Side *side, char ***short_args, char ***show_args)
{
  *short_args = *show_args = NULL;
  if (!side->rev)
    return;
  if (kind != VCS_SVN && strcmp(side->rev, INDEX_REV) != 0)
    *short_args = vcs_id_args(kind, side->rev, TRUE, side->rel);
  if (kind == VCS_GIT) { /* by its path in the work tree top, not under the folder it runs in */
    char *spec = g_strconcat(side->rev, ":", side->rel, NULL);
    *show_args = g_new0(char *, 3);
    (*show_args)[0] = g_strdup("show");
    (*show_args)[1] = spec;
  } else {
    *show_args = vcs_cat_args(kind, side->rev, side->rel, url);
  }
}

static void show_revisions(App *t, char **outs, gpointer data);

/* Shows a file in two versions side by side in one tab: new_rev's on the left, old_rev's on the
 * right, each gutter marking what differs from the other. Paths are relative to the work tree top
 * (they differ after a rename); a NULL rev or path is a missing side (the file was added or
 * deleted): the other one shows alone. */
void compare_revisions(App *t, const char *old_rev, const char *old_rel, const char *new_rev, const char *new_rel)
{
  static const char *const none[] = { NULL };
  Revisions *r;
  char **old_short, **old_show, **new_short, **new_show;
  GitRepo *repo = git_shown_repo(t);

  if (!t->project.scm_top) {
    next_temporary = FALSE;
    show_message(t, _("Nothing to compare"), _("This folder is not in a repository."));
    return;
  }
  r = g_new0(Revisions, 1);
  r->top = g_strdup(t->project.scm_top);
  r->kind = t->project.scm_kind;
  if (old_rev && old_rel)
    r->old = (Side){ g_strdup(old_rev), g_strdup(old_rel) };
  if (new_rev && new_rel)
    r->new = (Side){ g_strdup(new_rev), g_strdup(new_rel) };
  r->placing = placing_new(g_strdup_printf("r\x1f%s\x1f%s\x1f%s\x1f%s\x1f%s", r->top, r->old.rev ? r->old.rev : "",
                                           r->old.rel ? r->old.rel : "", r->new.rev ? r->new.rev : "",
                                           r->new.rel ? r->new.rel : ""));
  side_commands(r->kind, repo ? repo->svn_url : NULL, &r->old, &old_short, &old_show);
  side_commands(r->kind, repo ? repo->svn_url : NULL, &r->new, &new_short, &new_show);
#define OR_NONE(args) ((args) ? (const char *const *)(args) : none)
  git_run(t, r->kind, r->top, show_revisions, r, revisions_free, OR_NONE(old_short), OR_NONE(old_show),
          OR_NONE(new_short), OR_NONE(new_show), NULL);
#undef OR_NONE
  g_strfreev(old_short);
  g_strfreev(old_show);
  g_strfreev(new_short);
  g_strfreev(new_show);
}

void compare_revisions_temporary(App *t, const char *old_rev, const char *old_rel, const char *new_rev,
                                 const char *new_rel)
{
  compare_next_temporary();
  compare_revisions(t, old_rev, old_rel, new_rev, new_rel);
}

/* git answered compare_revisions(): outs = { old short commit, old file, new short commit, new file }. */
static void show_revisions(App *t, char **outs, gpointer data)
{
  Revisions *r = data;
  char *old_label = NULL, *new_label = NULL;
  char *old_path = write_revision(t, r->kind, &r->old, outs, &old_label);
  char *new_path = write_revision(t, r->kind, &r->new, outs + 2, &new_label);
  char *working = g_build_filename(r->top, r->new.rel ? r->new.rel : r->old.rel, NULL);
  Tab *left = NULL, *right = NULL;
  int position;

  if (old_path && new_path && strcmp(old_path, new_path) == 0) /* one version (svn's r0^ is r0): one side, */
    g_clear_pointer(&old_path, g_free); /* not a second tab on the same file, which would close the first */

  tabs_hold(t);
  if (!old_path && !new_path) {
    show_message(t, _("Nothing to compare"), _("The repository has no such version of this file."));
  } else if (placing_begin(t, r->placing, &position)) {
    if (new_path)
      left = open_version(t, new_path, new_label, working);
    if (old_path)
      right = open_version(t, old_path, old_label, working);
    if (left)
      diff_gutter_compare_file(left, old_path); /* NULL: the other side is missing, no marks */
    if (right)
      diff_gutter_compare_file(right, new_path);
    if (left && right)
      show_side_by_side(left, right);
    else
      select_tab(left ? left : right);
    placing_end(r->placing, left ? left : right, position); /* the tab holding both sides */
  }
  tabs_release(t);
  g_free(working);
  g_free(new_path);
  g_free(old_path);
  g_free(new_label);
  g_free(old_label);
}

void stop_comparing(App *t)
{
  Tab *tab = current_tab(t);

  if (tab && tab->kind == TAB_EDITOR && tab->compare.with) /* old versions: nothing to save */
    remove_tab(tab);
}

void toggle_unchanged_lines(App *t)
{
  Tab *tab = current_tab(t);

  if (tab && tab->kind == TAB_EDITOR)
    diff_gutter_toggle_unchanged(tab);
}

/* File history ------------------------------------------------------------------------------- */

static char *history_path;
static GPtrArray *history; /* "hash \x1f short \x1f date \x1f author \x1f subject" */

static void history_query(App *t, const char *text, guint generation)
{
  int shown = 0;

  for (guint i = 0; i < history->len; i++) {
    char **f = g_strsplit(g_ptr_array_index(history, i), "\x1f", 5);
    if (g_strv_length(f) == 5) {
      char *haystack = g_strjoin(" ", f[4], f[1], f[3], f[2], NULL);
      if (!*text || fuzzy_score(text, haystack) >= 0) {
        char *detail = g_strdup_printf("%s · %s · %s", f[1], f[2], f[3]);
        picker_add(t, generation, f[4], detail, f[0]);
        g_free(detail);
        shown++;
      }
      g_free(haystack);
    }
    g_strfreev(f);
  }
  if (!shown)
    picker_message(t, generation, history->len ? _("No matching commits") : _("This file has no commits yet"));
}

/* A commit was picked in File History: compare the file with it. */
static void history_choose(App *t, const char *commit)
{
  compare_with(t, history_path, commit);
}

/* The repository answered file_history(): outs = { the log }. */
static void show_history(App *t, char **outs, gpointer data)
{
  const Asked *asked = data;
  const char *path = asked->path;
  char *name = g_path_get_basename(path);
  g_autofree char *out = outs[0] ? vcs_git_file_log(asked->kind, outs[0]) : NULL;
  char *title;

  if (!out) {
    show_message(t, _("No history"), _("This file is not in a repository with commits."));
    g_free(name);
    return;
  }
  g_set_str(&history_path, path);
  if (!history)
    history = g_ptr_array_new_with_free_func(g_free);
  g_ptr_array_set_size(history, 0);
  char **lines = g_strsplit(out, "\n", -1);
  for (int i = 0; lines[i]; i++)
    if (*lines[i])
      g_ptr_array_add(history, g_strdup(lines[i]));
  g_strfreev(lines);

  title = g_strdup_printf(_("History of %s: pick a commit to compare with"), name);
  picker_open(t, title, history_query, history_choose);
  g_free(title);
  g_free(name);
}

void file_history(App *t, const char *path)
{
  char *dir = g_path_get_dirname(path);
  char *name = g_path_get_basename(path);
  Asked *asked = g_new0(Asked, 1);

  asked->path = g_strdup(path);
  asked->kind = vcs_kind_of(dir, NULL);
  if (asked->kind == VCS_GIT || asked->kind == VCS_NONE) {
    asked->kind = VCS_GIT;
    git_run(t, VCS_GIT, dir, show_history, asked, (GDestroyNotify)asked_free,
            (const char *const[]){ "log", "--follow", "-n", "500", "--date=format:%Y-%m-%d %H:%M",
                                   "--format=%H%x1f%h%x1f%ad%x1f%an%x1f%s", "--", name, NULL },
            NULL);
  } else {
    char **args = vcs_file_log_args(asked->kind, 500, name);
    git_run(t, asked->kind, dir, show_history, asked, (GDestroyNotify)asked_free, args, NULL);
    g_strfreev(args);
  }
  g_free(name);
  g_free(dir);
}

/* Temp files --------------------------------------------------------------------------------- */

static void delete_tree(const char *path)
{
  GDir *dir = g_dir_open(path, 0, NULL);
  const char *name;

  while (dir && (name = g_dir_read_name(dir))) {
    char *child = g_build_filename(path, name, NULL);
    if (g_file_test(child, G_FILE_TEST_IS_DIR) && !g_file_test(child, G_FILE_TEST_IS_SYMLINK))
      delete_tree(child);
    else
      g_remove(child);
    g_free(child);
  }
  if (dir)
    g_dir_close(dir);
  g_rmdir(path);
}

void remove_temp_dir(App *t)
{
  if (t->paths.temp)
    delete_tree(t->paths.temp);
}

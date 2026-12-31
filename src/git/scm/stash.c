/*
 * git stash for the Source Control panel (see scm.h): stashing the changes (with a message typed in
 * the picker), and popping, applying or dropping a stash picked from the list. The editors are saved
 * first, as git works on the files on disk; the panel's note says how it went. In Mercurial the
 * same goes through hg shelve and hg unshelve (a shelve is picked by its name).
 */
#include "git/scm/scm.h"

#include "application/i18n.h"

#include "editor/editor.h"
#include "git/scm/state.h"
#include "git/vcs.h"
#include "popups/picker.h"
#include "window/window.h"

#include <string.h>

static StashAction stash_action; /* what picking a stash does */
static GPtrArray *stashes;       /* "stash@{0}\t2 hours ago\tOn main: message", newest first; NULL while read */

/* git answered a stash command: its own words when it did nothing ("No local changes to save"). */
static void on_stashed(gboolean ok, const char *out, const char *err, gpointer data)
{
  if (!ok && out && strstr(out, "nothing changed")) /* hg shelve with no changes */
    scm_set_note(_("No local changes to stash"), FALSE);
  else if (!ok) {
    scm_set_note(*err ? err : _("git stash failed"), TRUE); /* a pop that conflicts: the stash stays */
    show_sidebar_page(scm.app, "scm");
  } else
    scm_set_note(g_str_has_prefix(out, "No local changes") ? _("No local changes to stash") : data, FALSE);
}

/* hg: the arguments of payload's shelve command (see on_saved_for_stash); *done: the note. */
static void hg_shelve_args(GPtrArray *args, const char *verb, const char *arg, const char **done)
{
  if (g_str_has_prefix(verb, "push")) {
    g_ptr_array_add(args, "shelve");
    if (strcmp(verb, "push-u") == 0)
      g_ptr_array_add(args, "--unknown");
    if (*arg) {
      g_ptr_array_add(args, "-m");
      g_ptr_array_add(args, (gpointer)arg);
    }
  } else if (strcmp(verb, "drop") == 0) {
    g_ptr_array_add(args, "shelve");
    g_ptr_array_add(args, "--delete");
    g_ptr_array_add(args, "--");
    g_ptr_array_add(args, (gpointer)arg);
    *done = _("Dropped the stash");
  } else {
    g_ptr_array_add(args, "unshelve");
    if (strcmp(verb, "apply") == 0)
      g_ptr_array_add(args, "--keep"); /* the shelve stays */
    g_ptr_array_add(args, "--name");
    g_ptr_array_add(args, (gpointer)arg);
    *done = strcmp(verb, "pop") == 0 ? _("Popped the stash") : _("Applied the stash");
  }
}

/* git: the arguments of payload's stash command; *done: the note. */
static void git_stash_args(GPtrArray *args, const char *verb, const char *arg, const char **done)
{
  g_ptr_array_add(args, "stash");
  if (g_str_has_prefix(verb, "push")) {
    g_ptr_array_add(args, "push");
    if (strcmp(verb, "push-u") == 0)
      g_ptr_array_add(args, "--include-untracked");
    if (*arg) { /* else git's own message: "WIP on main: ..." */
      g_ptr_array_add(args, "-m");
      g_ptr_array_add(args, (gpointer)arg);
    }
  } else {
    g_ptr_array_add(args, (gpointer)verb);
    g_ptr_array_add(args, (gpointer)arg);
    *done = strcmp(verb, "pop") == 0     ? _("Popped the stash")
            : strcmp(verb, "apply") == 0 ? _("Applied the stash")
                                         : _("Dropped the stash");
  }
}

/* The editors are saved: git stash (hg shelve / unshelve) runs as payload says ("push\tmessage",
 * "push-u\tmessage" with the untracked files, "pop\tstash@{0}", "apply\t...", "drop\t..."). */
static void on_saved_for_stash(App *t G_GNUC_UNUSED, gpointer data)
{
  char *verb = data, *arg = strchr(verb, '\t');
  GPtrArray *args = g_ptr_array_new();
  const char *done = _("Stashed");

  *arg++ = '\0';
  if (scm_kind() == VCS_HG)
    hg_shelve_args(args, verb, arg, &done);
  else
    git_stash_args(args, verb, arg, &done);
  g_ptr_array_add(args, NULL);
  scm_set_note(NULL, FALSE);
  scm_run_git((const char *const *)args->pdata, NULL, FALSE, on_stashed, (gpointer)done);
  g_ptr_array_free(args, TRUE);
  g_free(verb);
}

/* "Git: Stash…": the typed text is the stash's message. */
static void stash_query(App *t, const char *text, guint generation)
{
  char *message = g_strstrip(g_strdup(text)), *payload = g_strconcat("push\t", message, NULL);
  char *untracked = g_strconcat("push-u\t", message, NULL);
  const char *detail = *message ? message : _("type a message, or none");

  picker_add(t, generation, _("Stash"), detail, payload);
  picker_add(t, generation, _("Stash, untracked files too"), detail, untracked);
  g_free(untracked);
  g_free(payload);
  g_free(message);
}

static void stash_choose(App *t, const char *payload)
{
  save_all(t, on_saved_for_stash, g_strdup(payload));
}

void scm_stash(void)
{
  if (scm_kind() != VCS_HG && scm_git_only(_("Stash")))
    return;
  if (!scm.app || !scm.app->project.scm_top)
    return;
  picker_open(scm.app, _("Message for the stash (optional)"), stash_query, stash_choose);
}

/* The stashes ------------------------------------------------------------------------------- */

static void stashes_query(App *t, const char *text, guint generation)
{
  if (!stashes) {
    picker_message(t, generation, _("Reading the stashes…"));
    return;
  }
  if (stashes->len == 0)
    picker_message(t, generation, _("No stashes"));
  for (guint i = 0; i < stashes->len; i++) {
    char **f = g_strsplit(stashes->pdata[i], "\t", 3);
    if (g_strv_length(f) == 3 && (!*text || fuzzy_score(text, f[2]) >= 0)) {
      char *detail = g_strdup_printf("%s · %s", f[0], f[1]);
      picker_add(t, generation, f[2], detail, f[0]);
      g_free(detail);
    }
    g_strfreev(f);
  }
}

/* "git stash list" (hg shelve --list) answered. */
static void on_stashes(gboolean ok, const char *out, const char *err G_GNUC_UNUSED, gpointer data G_GNUC_UNUSED)
{
  char *hg = ok && scm_kind() == VCS_HG ? vcs_git_stashes(out) : NULL;
  char **lines = g_strsplit(hg ? hg : ok ? out : "", "\n", -1);

  g_free(hg);
  if (stashes)
    g_ptr_array_unref(stashes);
  stashes = g_ptr_array_new_with_free_func(g_free);
  for (int i = 0; lines[i]; i++)
    if (*lines[i])
      g_ptr_array_add(stashes, g_strdup(lines[i]));
  g_strfreev(lines);
  picker_requery(scm.app, stashes_query);
}

typedef struct {
  char *payload; /* see on_saved_for_stash */
  char *top;     /* the repository asked about: the answer may come after another project opened */
} DropAsked;

static void on_drop_answer(GObject *source, GAsyncResult *result, gpointer data)
{
  DropAsked *asked = data;

  if (gtk_alert_dialog_choose_finish(GTK_ALERT_DIALOG(source), result, NULL) != 1) {
    g_free(asked->payload);
  } else if (g_strcmp0(asked->top, scm.app->project.scm_top) != 0) {
    scm_set_note(_("Another repository is open now: no stash was dropped"), TRUE);
    g_free(asked->payload);
  } else {
    save_all(scm.app, on_saved_for_stash, asked->payload);
  }
  g_free(asked->top);
  g_free(asked);
}

static void stashes_choose(App *t, const char *ref)
{
  static const char *const verbs[] = { "pop", "apply", "drop" };
  char *payload = g_strconcat(verbs[stash_action], "\t", ref, NULL);

  if (stash_action != STASH_DROP) {
    save_all(t, on_saved_for_stash, payload);
    return;
  }
  GtkAlertDialog *dialog = gtk_alert_dialog_new(_("Drop %s?"), ref);
  const char *buttons[] = { _("Cancel"), _("Drop"), NULL };
  gtk_alert_dialog_set_detail(dialog, _("Its changes are lost."));
  gtk_alert_dialog_set_buttons(dialog, buttons);
  gtk_alert_dialog_set_cancel_button(dialog, 0);
  gtk_alert_dialog_set_default_button(dialog, 0);
  DropAsked *asked = g_new0(DropAsked, 1);
  asked->payload = payload;
  asked->top = g_strdup(t->project.scm_top);
  gtk_alert_dialog_choose(dialog, t->window, NULL, on_drop_answer, asked);
  g_object_unref(dialog);
}

void scm_pick_stash(StashAction action)
{
  static const char *const prompts[] = { N_("Pick a stash to pop"), N_("Pick a stash to apply"),
                                         N_("Pick a stash to drop") };
  const char *args[] = { "stash", "list", "--format=%gd%x09%cr%x09%gs", NULL };
  const char *shelves[] = { "shelve", "--list", NULL };

  if (scm_kind() != VCS_HG && scm_git_only(_("Stash")))
    return;

  if (!scm.app || !scm.app->project.scm_top)
    return;
  stash_action = action;
  g_clear_pointer(&stashes, g_ptr_array_unref);
  scm_run_git(scm_kind() == VCS_HG ? shelves : args, NULL, TRUE, on_stashes, NULL);
  picker_open(scm.app, _(prompts[action]), stashes_query, stashes_choose);
}

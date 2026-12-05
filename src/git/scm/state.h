/*
 * What the Source Control panel's files share: the panel's state (scm.c), running git (gitrun.c),
 * staging (staging.c), the commit message (message.c), the change lists (changes.c), branches
 * (branches.c), stashes (stash.c) and Commits (commits.c). Only those files include it.
 */
#pragma once

#include "app.h"

typedef struct {
  char *path;     /* relative to the work tree top */
  char *old_path; /* renames: where it was */
  char code;      /* M A D R C U(ntracked) !(conflict) */
} Change;

typedef struct {
  App *app;
  GtkWidget *message; /* GtkTextView */
  GtkWidget *placeholder;
  GtkWidget *commit, *pull, *push;
  gboolean narrow;             /* the panel is too narrow for Pull's and Push's words: they show arrows */
  char *pull_text, *push_text; /* their words ("Update", "Push ↑2") */
  GtkLabel *note;              /* the last error or result */
  GtkListView *changes_view;
  GListStore *changes_model; /* TcodeScmRow: Staged Changes and Changes sections + file rows */
  gboolean staged_open, changes_open;
  GtkListBox *commits_list;
  GtkListBox *repos_list; /* Repositories: shown when the project holds more than one */
  GtkWidget *repos_box;
  GtkWidget *init_box;    /* outside any repository: Initialize Repository with a choice of kind */
  GtkDropDown *init_kind; /* Git, Mercurial, Subversion */
  GtkWidget *init_url;    /* Subversion: the server's URL to check out from (empty: a local repository) */
  GtkWidget *commits_box;
  GtkPaned *split;             /* resizable divider between Staged/Changes and Commits */
  int split_pos;               /* saved divider position while Commits is folded */
  gboolean split_placed;       /* the divider got its first place (place_split) */
  guint split_idle;            /* placing it */
  int commits_px;              /* Commits' height from the session (0: COMMITS_PX) */
  gboolean commits_stale;      /* HEAD moved while Commits was folded: listed once it opens */
  GPtrArray *staged, *changes; /* Change */
  char *head;                  /* the commit HEAD is at: commits are listed again when it moves */
  char *upstream;
  int ahead, behind;
  gboolean initial;    /* no commit yet */
  gboolean busy;       /* a git command that changes the repository runs */
  gboolean committing; /* a commit waits for the editors to save */
  GQueue waiting;      /* such commands that wait for it (GitCall) */
  char *open_commit;   /* the commit whose files are shown */
  /* Up and Down in the message go through the earlier commits' messages, as in a shell. */
  GPtrArray *history; /* their messages, newest first; NULL until the first Up */
  gboolean history_asked;
  int recalled;       /* the one shown, -1 for what was typed */
  int pending;        /* a step asked for while the history loads (+1 Up, -1 Down, 0 none) */
  char *draft;        /* what was typed before the first Up */
  gboolean recalling; /* the message is being replaced by one of them */
} ScmState;

extern ScmState scm;

/* The line under the buttons: the last result ("Committed") or error (in red); NULL hides it. */
void scm_set_note(const char *text, gboolean error);

/* The shown repository's kind: git, or hg / svn (no index: t-code keeps their staged paths in
 * gitstatus.c's GitRepo, and their answers are translated into git's formats by vcs.c). */
static inline VcsKind scm_kind(void)
{
  return scm.app ? scm.app->project.scm_kind : VCS_NONE;
}

typedef void (*GitDone)(gboolean ok, const char *out, const char *err, gpointer data);

/* Runs the shown repository's program (git, hg or svn: scm_kind()) in its work tree with args
 * (NULL-terminated, without the program); input goes to its stdin. Commands that
 * change the repository (not quiet) run one after another; quiet ones (background reads) at once.
 * done gets git's output (err stripped) and owns data; drop releases data when done is never
 * called (no repository, git does not start, the window closes). */
void scm_run_git_owned(const char *const *args, const char *input, gboolean quiet, GitDone done, gpointer data,
                       GDestroyNotify drop);
void scm_run_git(const char *const *args, const char *input, gboolean quiet, GitDone done, gpointer data);
/* A command that changes the repository and shows only its failure (failure: the note when git says
 * nothing). */
void scm_run_simple(const char *const *args, const char *failure);

/* "Git: ..." commands that hg or svn has no answer for yet: the note says so; returns whether it
 * did (the command stops then). */
gboolean scm_git_only(const char *what);

/* staging.c: + and − on a file or a section, ↶ (after asking). */
void scm_stage(const char *path);
void scm_unstage(const Change *c);
void scm_discard(const Change *c);
void scm_stage_all(void);
void scm_unstage_all(void);

/* message.c: the Commit button (and Ctrl+Enter); HEAD moved: the message history is read again at the
 * next Up; the message box's "changed" and key handlers (Ctrl+Enter, Up / Down through the history). */
void scm_commit(void);
void scm_forget_history(void);
void scm_on_message_changed(GtkTextBuffer *buffer, gpointer data);
gboolean scm_on_message_key(GtkEventControllerKey *controller, guint key, guint code, GdkModifierType state,
                            gpointer data);

/* The panel's lists: puts a row's main content in a flat button that activates the row. */
GtkWidget *scm_open_button(GtkWidget *row, GtkWidget *content);
/* The colored status letter on the right of a row (M, A, D, R, U, !). */
GtkWidget *scm_code_label(char code);
/* A file's row: name, its folder dimmed; *box_out takes the buttons and the letter on the right. */
GtkWidget *scm_file_row(const char *path, char code, GtkWidget **box_out);
/* A small flat button with an icon (tcode-add-symbolic, ...), shown on hover. */
GtkWidget *scm_icon_button(const char *icon, const char *tooltip);
/* changes.c: the virtualized GtkListView holding Staged Changes and Changes (collapsible headers +
 * file rows, single-click diff, double/middle-click keep, right-click menu). */
GtkWidget *scm_changes_view(void);
void scm_rebuild_changes(void);
/* Counts file rows in the changes model for staged or unstaged changes (used by tests). */
guint scm_changes_model_count(gboolean staged);
gboolean scm_changes_model_has_changelist(gboolean staged, const char *name);

/* scm.c: calls kept(list, row) for a double click (its first click activated the row) or a middle click
 * on a row of list. */
void scm_attach_keep(GtkListBox *list, void (*kept)(GtkListBox *list, GtkListBoxRow *row));

/* commits.c: makes scm.commits_list the Commits list (its clicks, tooltips and right-click menu),
 * and lists the last 100 commits of HEAD (scm.head) in it again. */
void commits_attach(void);
void commits_load(void);

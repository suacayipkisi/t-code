/*
 * The Source Control panel, the second sidebar page (Ctrl+Shift+G): a commit
 * message with Commit, Pull and Push, the Staged Changes and Changes lists, and the last commits.
 * Also the branches: switching (the status bar's branch, "Git: Checkout to…") and creating them.
 * scm.c is the panel, branches.c the remote and the branches, stash.c git stash, commits.c the
 * Commits list.
 */
#pragma once

#include "app.h"

/* Creates the panel. */
GtkWidget *scm_panel(App *t);

/* Fills the panel from the output of "git status --porcelain=v2 --branch -z --untracked-files=all
 * --ignored=matching" (ignored files and nested repositories are not changes)
 * (size bytes; out NULL: not a repository, or git failed). gitstatus.c calls it with each answer. */
void scm_update(App *t, const char *out, gsize size);

/* The project's repositories (git_repos()) or one's branch or change count changed: Repositories is
 * listed again (shown only for more than one; a click shows that one in the panel). */
void scm_repos_changed(App *t);

/* Outside any repository the panel offers to make one in the project folder: git init, hg init, or
 * for Subversion a checkout of url (svn checkout --force: the files stay, unknown until added) or,
 * with no url, a repository of its own made in ~/.local/share/t-code/svn/<name> (with a trunk) and
 * checked out. Then the repositories are looked for again; a failure (the program missing) shows in
 * the panel's note. url is only for Subversion. */
void scm_init_repository(VcsKind kind, const char *url);

/* Whether the Commits section is open (not folded), and opening or folding it (the session keeps it). */
gboolean scm_commits_shown(void);
void scm_show_commits(gboolean shown);

/* Commits' height below the divider in pixels (kept while it is folded; 0 before the panel has a height
 * and none was given), and giving it one (the session keeps it). */
int scm_commits_height(void);
void scm_set_commits_height(int px);

/* Empties the panel at once (another project was opened); the next git status fills it again. The
 * commit message stays: session_load_project() puts the new project's draft in it. */
void scm_reset(void);

/* The commit message typed but not committed yet (stripped; "" for none), and putting one back (the
 * session keeps it per project until the commit). */
char *scm_message(void);
void scm_set_message(const char *message);

/* "Stage Hunk…" / "Unstage Hunk…" (staged): saves the editors first when staging, then lists the
 * file's hunks in the picker, each by its first changed line and its "@@" line; the one picked is
 * applied to the index (its menu; the tests call it). */
void scm_choose_hunk(const char *path, gboolean staged);

/* Talking to the remote, in the background (the panel's note says how it went): git push (a branch
 * without an upstream goes to origin under its name), git pull, git fetch --prune. */
void scm_push(void);
void scm_pull(void);
void scm_fetch(void);

/* "Git: Checkout to…" and the status bar's branch: the branches (local first by their last commit,
 * then remote ones without a local branch of their name) in the picker, and "+ Create new branch…";
 * a typed name that is no branch offers to create it. The editors are saved, then git switch runs
 * (--track for a remote branch, -c for a new one); git's complaint shows in the panel. */
void scm_switch_branch(void);

/* "Git: Create Branch…": the picker takes the new branch's name; git switch -c. */
void scm_create_branch(void);

/* "Git: Stash…": the picker takes an optional message, then stashes the changes (the tracked files
 * or the untracked ones too). "Git: Pop / Apply / Drop Stash…": the stashes in the picker; the one
 * picked is popped, applied or (after asking) dropped. The editors are saved first. */
typedef enum { STASH_POP, STASH_APPLY, STASH_DROP } StashAction;
void scm_stash(void);
void scm_pick_stash(StashAction action);

/* "Subversion: Changelists…": the working copy's changelists in the picker; picking one stages its
 * files (the commit then takes that changelist), a typed name (or a listed one's second row) puts
 * the staged files in that changelist (svn changelist), and "Remove from Changelist" takes them out.
 * Subversion only: elsewhere the panel says so. */
void scm_changelists(void);

/* Opens the n-th commit of Commits (from 0) in a tab: its message, author, line counts and diff
 * (its right-click menu's "Open Commit Details"; the tests call it). */
void scm_open_commit_details(int n);

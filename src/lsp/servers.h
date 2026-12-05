/*
 * The language servers t-code knows (client.c runs them): which one a file gets, its command line,
 * where its program is, and what it is told at the start. Next to the built-in ones, the servers
 * plugins declare ("lsp" in plugin.json) get a kind each, SERVER_PLUGIN and up, and run the same way.
 */
#pragma once

#include "app.h"

typedef enum {
  SERVER_CLANGD,
  SERVER_PYTHON,
  SERVER_GO,
  SERVER_RUST,
  SERVER_TYPESCRIPT, /* JavaScript too */
  SERVER_JSON,
  SERVER_YAML,
  SERVER_MARKDOWN,
  SERVER_CMAKE,
  SERVER_NONE,
  SERVER_PLUGIN = 100, /* and up: a plugin's server, the same number for it until t-code quits */
} ServerKind;

/* Whether a server comes back quickly when started again (its index on disk, or none), so it may be
 * restarted to give back memory: not gopls, rust-analyzer or a plugin's server (jdtls), which load
 * the whole workspace again. */
gboolean server_restarts_cheaply(ServerKind kind);

/* The server an editor's file gets (by its language or name), or SERVER_NONE. A built-in server
 * turned off in Settings gives way to a plugin's for the same files; a built-in one that is on wins,
 * unless it is not installed. */
ServerKind server_kind_for_tab(Tab *tab);

/* A built-in server's stable id ("clangd", "pylsp"; settings.ini's language-servers-off) and what
 * it is for ("C and C++"); server_by_id gives SERVER_NONE for an unknown id. */
const char *server_id(ServerKind kind);
const char *server_title(ServerKind kind);
ServerKind server_by_id(const char *id);

/* Whether a built-in server is on (Settings, Language Servers); plugins' servers always are. */
gboolean server_enabled(App *t, ServerKind kind);

/* Seconds the server runs on while no tab of its files is shown, then stops until one is (-1: never):
 * settings.server_hidden, or what its plugin's "hidden-stop" says. */
int server_hidden_seconds(App *t, ServerKind kind);

/* The request that reads the text of a document in a URI scheme other than file ("jdt":
 * "java/classFileContents", a plugin's "uri-contents"), or NULL. */
const char *server_contents_request(ServerKind kind, const char *scheme);

/* The server's program's name ("clangd", "pylsp"): for messages and the status bar. */
const char *server_name(ServerKind kind);

/* The language a server is restarted by ("python", "rust"; NULL for clangd: C or C++). */
const char *server_language(ServerKind kind);

/* The file's languageId for didOpen ("cpp", "javascriptreact", "jsonc", ...). */
const char *server_language_id(ServerKind kind, Tab *tab);

/* The server's command line (NULL-terminated, g_strfreev): its program where it is found (see
 * server_program), its flags, and clangd's from server_clangd_flags. */
char **server_argv(App *t, ServerKind kind);

/* clangd's flags as settings.clangd and settings.clang_tidy say, the extra ones last (g_strfreev). */
char **server_clangd_flags(const App *t);

/* GLIBC_TUNABLES for clangd: inherited (may be NULL) plus the malloc arenas and mmap threshold the
 * settings ask for, each unless inherited sets it already; NULL when nothing is added (g_free). */
char *server_clangd_tunables(const App *t, const char *inherited);

/* clangd's TMPDIR for its preamble files: <cache>/t-code/preambles/<t-code's pid>, made (NULL if it
 * cannot be); the folders of t-code processes that are gone are deleted with what their clangd left
 * behind. cache: NULL for the user's cache folder (tests pass their own). */
char *server_preamble_dir(const char *cache);

/* Whether the server can run: clangd is taken as there, the others must be found (a plugin's server
 * whose program is missing serves nothing, quietly; the Plugins window says it is not found). */
gboolean server_installed(App *t, ServerKind kind);

/* Whether a plugin's server program is there: argv0 relative to the plugin's folder dir when it holds
 * a "/", else on PATH or in the folders language installers use (as for the built-in servers). */
gboolean server_program_found(const char *argv0, const char *dir);

/* The program's name when a built-in server is not installed (an editor offers to install it), else
 * NULL. */
const char *server_missing(App *t, ServerKind kind);

/* initializationOptions, and the settings sent after initialize and given when the server asks
 * (workspace/configuration); NULL for none. */
char *server_options(ServerKind kind, App *t);
char *server_settings(ServerKind kind, App *t);

/* The tsserver.js of the TypeScript nearest to file: node_modules/typescript in its folder or one
 * above it, up to root (a package inside the project, the way other editors take its folder as the
 * root). NULL when there is none: the server looks in root and next to itself. */
char *server_typescript_path(const char *file, const char *root);

/* The tsserver.js of the TypeScript the server was installed with (beside it in npm's folders), for
 * a project not trusted (project/trust.h): the server would otherwise load the project's own. NULL
 * when there is none. */
char *server_global_typescript(void);

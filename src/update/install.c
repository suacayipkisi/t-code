/*
 * Updating t-code the way it was installed (see install.h). GLib / GIO only: tested without a display, with
 * fake rpm / dnf / dpkg-query / apt-cache / pkexec scripts first on PATH.
 */
#include "update/install.h"

#include "application/i18n.h"
#include "plugins/ed25519.h"

#include <errno.h>
#include <gio/gio.h>
#include <glib/gstdio.h>
#include <json-glib/json-glib.h>
#include <stdlib.h>
#include <string.h>
#ifndef G_OS_WIN32
#include <sys/utsname.h>
#endif

#define PACKAGE_NAME "t-code-ide" /* every distribution's package is called so */
#define SNAP_INFO "https://api.snapcraft.io/v2/snaps/info/" PACKAGE_NAME
#define SNAP_HEADER "Snap-Device-Series: 16" /* the Store answers nothing without it */

/* Asking the package tools ----------------------------------------------------------------------- */

/* What argv printed when it ran and succeeded (stripped), else NULL. Free it. */
static char *output_of(const char *const *argv)
{
  char *out = NULL;
  int status = 0;

  if (!g_spawn_sync(NULL, (char **)argv, NULL, G_SPAWN_SEARCH_PATH | G_SPAWN_STDERR_TO_DEV_NULL, NULL, NULL, &out, NULL,
                    &status, NULL))
    return NULL;
  if (!g_spawn_check_wait_status(status, NULL)) {
    g_free(out);
    return NULL;
  }
  return g_strstrip(out);
}

static gboolean have(const char *program)
{
  char *found = g_find_program_in_path(program);
  gboolean there = found != NULL;

  g_free(found);
  return there;
}

/* Whether the package tool's answer about who owns exe names t-code's package. */
static gboolean owned_by_package(const char *answer)
{
  return answer && (strcmp(answer, PACKAGE_NAME) == 0 || g_str_has_prefix(answer, PACKAGE_NAME ":") ||
                    g_str_has_prefix(answer, PACKAGE_NAME "-"));
}

/* A Copr repository's id, "copr:<host>:<owner>:<project>": the API that names its latest build. */
static void copr_source(Install *install, const char *repo)
{
  char **parts = g_strsplit(repo, ":", -1);

  if (g_strv_length(parts) == 4 && strcmp(parts[0], "copr") == 0 && *parts[1] && !strpbrk(parts[1], "/?#@")) {
    char *owner = g_uri_escape_string(parts[2], NULL, FALSE), *project = g_uri_escape_string(parts[3], NULL, FALSE);

    install->source = SOURCE_COPR;
    install->source_url =
        g_strdup_printf("https://%s/api_3/package/?ownername=%s&projectname=%s&packagename=" PACKAGE_NAME
                        "&with_latest_succeeded_build=true",
                        parts[1], owner, project);
    g_free(owner);
    g_free(project);
  }
  g_strfreev(parts);
}

/* An apt source line's words ("500", "https://…/ubuntu", "noble/main", "amd64", "Packages"): its
 * Packages.gz for that suite, component and architecture (https only). */
static void apt_source(Install *install, char **words, int count)
{
  const char *slash = count >= 4 ? strchr(words[2], '/') : NULL;

  if (slash && slash != words[2] && slash[1] && g_str_has_prefix(words[1], "https://")) {
    char *suite = g_strndup(words[2], slash - words[2]);
    char *base = g_str_has_suffix(words[1], "/") ? g_strndup(words[1], strlen(words[1]) - 1) : g_strdup(words[1]);

    install->source = SOURCE_APT;
    install->source_url = g_strdup_printf("%s/dists/%s/%s/binary-%s/Packages.gz", base, suite, slash + 1, words[3]);
    g_free(base);
    g_free(suite);
  }
}

/* dnf: "@commandline" for a package installed from a file, the repository's id otherwise. */
static void rpm_origin(Install *install)
{
  char *repo = output_of(
      (const char *const[]){ "dnf", "-C", "repoquery", "--installed", "--qf", "%{from_repo}\n", PACKAGE_NAME, NULL });

  if (repo && strcmp(repo, "@commandline") == 0) {
    install->kind = INSTALL_RPM;
    install->dist = output_of((const char *const[]){ "rpm", "--eval", "%{?dist}", NULL });
    if (install->dist && !g_regex_match_simple("^\\.fc[0-9]+$", install->dist, 0, 0))
      g_clear_pointer(&install->dist, g_free); /* not Fedora's tag: any release .rpm */
  } else if (repo && *repo) {
    install->kind = INSTALL_REPOSITORY;
    install->repository = g_strdup(strstr(repo, "copr") ? "Copr" : repo);
    install->upgrade = g_strdup("sudo dnf upgrade");
    copr_source(install, repo);
  } /* dnf did not answer: the release page, nothing is guessed */
  g_free(repo);
}

/* apt-cache policy: the installed version's sources; only /var/lib/dpkg/status means a file. */
static void deb_origin(Install *install)
{
  char *policy = output_of((const char *const[]){ "apt-cache", "policy", PACKAGE_NAME, NULL });
  char **lines = g_strsplit(policy ? policy : "", "\n", -1);
  gboolean installed = FALSE, local = FALSE;
  char *repository = NULL;

  for (char **line = lines; *line; line++) {
    char **words = g_strsplit_set(g_strstrip(*line), " \t", -1);
    int count = (int)g_strv_length(words);

    if (count && strcmp(words[0], "***") == 0)
      installed = TRUE;
    else if (installed && count >= 2 && (words[1][0] == '/' || strstr(words[1], "://"))) {
      if (strstr(words[1], "://")) {
        if (!repository) {
          repository = g_strdup(strstr(words[1], "launchpad") ? "the PPA" : words[1]);
          apt_source(install, words, count);
        }
      } else
        local = TRUE;
    } else if (installed && count >= 2) /* the next version's line: the installed one's sources ended */
      installed = FALSE;
    g_strfreev(words);
  }
  if (repository) {
    install->kind = INSTALL_REPOSITORY;
    install->repository = repository;
    install->upgrade = g_strdup("sudo apt update && sudo apt upgrade");
  } else if (local)
    install->kind = INSTALL_DEB;
  g_strfreev(lines);
  g_free(policy);
}

/* xbps-query: a repository's URL, else a local folder (a release file added with xbps-rindex). */
static void xbps_origin(Install *install)
{
  char *repo = output_of((const char *const[]){ "xbps-query", "-p", "repository", PACKAGE_NAME, NULL });

  if (repo && strstr(repo, "://")) {
    install->kind = INSTALL_REPOSITORY;
    install->repository = g_strdup(repo);
    install->upgrade = g_strdup("sudo xbps-install -Su");
  } else
    install->kind = INSTALL_XBPS;
  install->musl = g_file_test("/lib/ld-musl-x86_64.so.1", G_FILE_TEST_EXISTS);
  g_free(repo);
}

/* pacman: a package its sync databases know came from a repository; else from a file (pacman -U). */
static void pacman_origin(Install *install)
{
  char *sync = output_of((const char *const[]){ "pacman", "-Si", PACKAGE_NAME, NULL });

  if (sync) {
    install->kind = INSTALL_REPOSITORY;
    install->repository = g_strdup(_("your pacman repositories"));
    install->upgrade = g_strdup("sudo pacman -Syu");
  } else
    install->kind = INSTALL_PACMAN;
  g_free(sync);
}

Install *install_detect(const char *exe)
{
  Install *install = g_new0(Install, 1);
  const char *appimage = g_getenv("APPIMAGE");
  char *owner;

  install->exe = g_strdup(exe);
#ifdef G_OS_WIN32
  (void)appimage;
  (void)owner;
  char *bin = g_path_get_dirname(exe), *folder = g_path_get_dirname(bin);
  char *uninstaller = g_build_filename(folder, "unins000.exe", NULL);
  if (g_file_test(uninstaller, G_FILE_TEST_IS_REGULAR))
    install->kind = INSTALL_WINDOWS;
  g_free(uninstaller);
  g_free(folder);
  g_free(bin);
  return install;
#endif
  if (appimage && *appimage && g_path_is_absolute(appimage)) {
    install->kind = INSTALL_APPIMAGE;
    g_set_str(&install->exe, appimage);
  } else if (g_getenv("SNAP")) {
    install->kind = INSTALL_REPOSITORY;
    install->repository = g_strdup("the Snap Store");
    install->upgrade = g_strdup("snap refresh t-code-ide");
    install->source = SOURCE_SNAP;
    install->source_url = g_strdup(SNAP_INFO);
    install->source_header = g_strdup(SNAP_HEADER);
  } else if (g_getenv("FLATPAK_ID")) { /* Flathub or a release bundle: the sandbox cannot tell them apart */
    install->kind = INSTALL_REPOSITORY;
    install->repository = g_strdup("Flatpak");
    install->upgrade = g_strdup("flatpak update");
  } else if (have("rpm") &&
             owned_by_package(owner = output_of((const char *const[]){ "rpm", "-qf", "--qf", "%{NAME}", exe, NULL }))) {
    g_free(owner);
    rpm_origin(install);
  } else if (have("dpkg-query") &&
             owned_by_package(owner = output_of((const char *const[]){ "dpkg-query", "-S", exe, NULL }))) {
    g_free(owner);
    deb_origin(install);
  } else if (have("xbps-query") &&
             owned_by_package(owner = output_of((const char *const[]){ "xbps-query", "-o", exe, NULL }))) {
    g_free(owner);
    xbps_origin(install);
  } else if (have("pacman") &&
             owned_by_package(owner = output_of((const char *const[]){ "pacman", "-Qoq", exe, NULL }))) {
    g_free(owner);
    pacman_origin(install);
  }
  return install;
}

void install_free(Install *install)
{
  if (!install)
    return;
  g_free(install->exe);
  g_free(install->repository);
  g_free(install->upgrade);
  g_free(install->dist);
  g_free(install->source_url);
  g_free(install->source_header);
  g_free(install);
}

/* What the repository has ------------------------------------------------------------------------ */

/* A package version without its epoch ("1:") and release ("-1", "-1~noble1"): "0.5.3". */
static char *plain_version(const char *version)
{
  const char *colon = version ? strchr(version, ':') : NULL;
  const char *start = colon ? colon + 1 : version;
  gsize length = start ? strcspn(start, "-~+") : 0;

  return length ? g_strndup(start, length) : NULL;
}

static JsonObject *object_member(JsonObject *object, const char *name)
{
  JsonNode *node = object && json_object_has_member(object, name) ? json_object_get_member(object, name) : NULL;
  return node && JSON_NODE_HOLDS_OBJECT(node) ? json_node_get_object(node) : NULL;
}

static const char *string_member(JsonObject *object, const char *name)
{
  JsonNode *node = object && json_object_has_member(object, name) ? json_object_get_member(object, name) : NULL;
  return node && JSON_NODE_HOLDS_VALUE(node) && json_node_get_value_type(node) == G_TYPE_STRING
             ? json_node_get_string(node)
             : NULL;
}

/* Copr: {"builds": {"latest_succeeded": {"source_package": {"version": "0.5.3-1"}}}}. */
static char *copr_version(JsonObject *root)
{
  JsonObject *build = object_member(object_member(root, "builds"), "latest_succeeded");
  return plain_version(string_member(object_member(build, "source_package"), "version"));
}

/* The Snap Store: {"channel-map": [{"channel": {"name": "stable", "architecture": "amd64"}, "version": …}]}. */
static char *snap_version(JsonObject *root)
{
  JsonNode *node =
      root && json_object_has_member(root, "channel-map") ? json_object_get_member(root, "channel-map") : NULL;
  JsonArray *map = node && JSON_NODE_HOLDS_ARRAY(node) ? json_node_get_array(node) : NULL;

  for (guint i = 0; map && i < json_array_get_length(map); i++) {
    JsonNode *each = json_array_get_element(map, i);
    JsonObject *entry = JSON_NODE_HOLDS_OBJECT(each) ? json_node_get_object(each) : NULL;
    JsonObject *channel = object_member(entry, "channel");

    if (g_strcmp0(string_member(channel, "name"), "stable") == 0 &&
        g_strcmp0(string_member(channel, "architecture"), "amd64") == 0) /* only x86_64 is built */
      return plain_version(string_member(entry, "version"));
  }
  return NULL;
}

/* A Packages file: the Version of t-code's package stanza. */
static char *apt_version(const char *packages)
{
  char **stanzas = g_strsplit(packages, "\n\n", -1);
  char *version = NULL;

  for (char **stanza = stanzas; *stanza && !version; stanza++) {
    char **lines = g_strsplit(*stanza, "\n", -1);
    gboolean ours = FALSE;
    const char *found = NULL;

    for (char **line = lines; *line; line++) {
      if (strcmp(g_strchomp(*line), "Package: " PACKAGE_NAME) == 0)
        ours = TRUE;
      else if (g_str_has_prefix(*line, "Version: "))
        found = *line + strlen("Version: ");
    }
    if (ours && found)
      version = plain_version(found);
    g_strfreev(lines);
  }
  g_strfreev(stanzas);
  return version;
}

/* A gzip file's contents (NUL-terminated), or NULL when it is not one. */
static char *gunzip(GBytes *bytes)
{
  GConverter *zlib = G_CONVERTER(g_zlib_decompressor_new(G_ZLIB_COMPRESSOR_FORMAT_GZIP));
  GInputStream *memory = g_memory_input_stream_new_from_bytes(bytes);
  GInputStream *in = g_converter_input_stream_new(memory, zlib);
  GOutputStream *out = g_memory_output_stream_new_resizable();
  char *text = NULL;

  if (g_output_stream_splice(out, in, G_OUTPUT_STREAM_SPLICE_CLOSE_SOURCE | G_OUTPUT_STREAM_SPLICE_CLOSE_TARGET, NULL,
                             NULL) >= 0) {
    GBytes *plain = g_memory_output_stream_steal_as_bytes(G_MEMORY_OUTPUT_STREAM(out));
    gsize length;
    const char *data = g_bytes_get_data(plain, &length);

    text = g_strndup(data, length);
    g_bytes_unref(plain);
  }
  g_object_unref(out);
  g_object_unref(in);
  g_object_unref(memory);
  g_object_unref(zlib);
  return text;
}

char *install_source_version(const Install *install, GBytes *answer)
{
  gsize length;
  const char *data = answer ? g_bytes_get_data(answer, &length) : NULL;
  char *version = NULL;

  if (!install || !data || !length)
    return NULL;
  if (install->source == SOURCE_APT) {
    char *packages = gunzip(answer);
    version = packages ? apt_version(packages) : NULL;
    g_free(packages);
  } else if (install->source == SOURCE_COPR || install->source == SOURCE_SNAP) {
    JsonParser *parser = json_parser_new();

    if (json_parser_load_from_data(parser, data, (gssize)length, NULL)) {
      JsonNode *root = json_parser_get_root(parser);
      JsonObject *object = root && JSON_NODE_HOLDS_OBJECT(root) ? json_node_get_object(root) : NULL;
      version = install->source == SOURCE_COPR ? copr_version(object) : snap_version(object);
    }
    g_object_unref(parser);
  }
  return version;
}

/* Versions ---------------------------------------------------------------------------------- */

#define VERSION_ROUNDS 8 /* versions do not carry more numbers than that */

/* The next number of a dotted version: "0.3.0", "v0.4", "0.4.1-rc2" (a pre-release counts only by
 * its own numbers). next ends on the rest's first dot or the string's end. */
static long next_number(const char *s, char **next)
{
  char *end;
  long number = strtol(s, &end, 10);

  if (*end) { /* nothing came out ("rc…"), or more of the version follows: to the next dot or the end */
    const char *dot = strchr(end, '.');
    *next = (char *)(dot ? dot + 1 : end + strlen(end));
  } else
    *next = end;
  return number;
}

/* TRUE when theirs is a version above ours ("0.4" above "0.3.0"): number by number, and nothing
 * else — 0.3.0-rc2 sits with 0.3.0. */
gboolean newer_version(const char *ours, const char *theirs)
{
  char *a, *b;

  if (*ours == 'v')
    ours++;
  if (*theirs == 'v')
    theirs++;
  for (int round = 0; round < VERSION_ROUNDS; round++) {
    long ours_number = next_number(ours, &a), theirs_number = next_number(theirs, &b);

    if (ours_number != theirs_number)
      return theirs_number > ours_number;
    if (!*a && !*b)
      break;
    ours = a;
    theirs = b;
  }
  return FALSE;
}

/* Which release file ----------------------------------------------------------------------------- */

static gboolean x86_64(void)
{
#ifdef G_OS_WIN32
  return sizeof(void *) == 8 && !g_getenv("PROCESSOR_ARCHITEW6432") &&
         g_strcmp0(g_getenv("PROCESSOR_ARCHITECTURE"), "AMD64") == 0;
#else
  struct utsname name;

  return uname(&name) == 0 && strcmp(name.machine, "x86_64") == 0;
#endif
}

gboolean install_wants(const Install *install, const char *name)
{
  switch (install->kind) {
    case INSTALL_APPIMAGE: return g_str_has_prefix(name, "t-code-") && g_str_has_suffix(name, "-x86_64.AppImage");
    case INSTALL_RPM: {
      g_autofree char *suffix = g_strconcat(install->dist ? install->dist : "", ".x86_64.rpm", NULL);
      return g_str_has_prefix(name, PACKAGE_NAME "-") && g_str_has_suffix(name, suffix);
    }
    case INSTALL_DEB: return g_str_has_prefix(name, PACKAGE_NAME "_") && g_str_has_suffix(name, "_amd64.deb");
    case INSTALL_XBPS:
      return g_str_has_prefix(name, PACKAGE_NAME "-") &&
             g_str_has_suffix(name, install->musl ? ".x86_64-musl.xbps" : ".x86_64.xbps");
    case INSTALL_PACMAN:
      return g_str_has_prefix(name, PACKAGE_NAME "-") && g_str_has_suffix(name, "-x86_64.pkg.tar.zst");
    case INSTALL_WINDOWS:
      return g_str_has_prefix(name, "t-code-") && g_str_has_suffix(name, "-windows-x86_64-setup.exe");
    default: return FALSE;
  }
}

gboolean install_can_update(const Install *install)
{
  switch (install->kind) {
    case INSTALL_APPIMAGE:
    case INSTALL_WINDOWS: return x86_64();
    case INSTALL_RPM:
    case INSTALL_DEB:
    case INSTALL_XBPS:
    case INSTALL_PACMAN: return x86_64() && have("pkexec");
    default: return FALSE;
  }
}

/* Checking what came --------------------------------------------------------------------------- */

gboolean install_sums_signed(const char *sums, gsize length, const char *signature, const char *key)
{
  char *signature_text = g_strstrip(g_strdup(signature ? signature : "")), *key_text = g_strstrip(g_strdup(key));
  gsize signature_length = 0, key_length = 0;
  guint8 *signature_bytes = *signature_text ? g_base64_decode(signature_text, &signature_length) : NULL;
  guint8 *key_bytes = *key_text ? g_base64_decode(key_text, &key_length) : NULL;
  gboolean good = signature_length == 64 && key_length == 32 &&
                  ed25519_verify(signature_bytes, (const guint8 *)sums, length, key_bytes);

  g_free(signature_bytes);
  g_free(key_bytes);
  g_free(signature_text);
  g_free(key_text);
  return good;
}

/* sha256sum's lines: 64 hex digits, a space, a space or '*' (binary), the name. */
char *install_sums_lookup(const char *sums, const char *name)
{
  char **lines = g_strsplit(sums, "\n", -1), *found = NULL;

  for (char **line = lines; *line && !found; line++) {
    const char *l = *line;
    gsize hex = strspn(l, "0123456789abcdefABCDEF");

    if (hex == 64 && l[64] == ' ' && (l[65] == ' ' || l[65] == '*')) {
      char *rest = g_strdup(l + 66);

      g_strchomp(rest); /* a \r from somewhere */
      if (strcmp(rest, name) == 0)
        found = g_ascii_strdown(l, 64);
      g_free(rest);
    }
  }
  g_strfreev(lines);
  return found;
}

gboolean install_file_matches(const char *path, const char *hex, GError **error)
{
  GChecksum *sha256 = g_checksum_new(G_CHECKSUM_SHA256);
  FILE *file = g_fopen(path, "rb");
  guint8 buffer[64 * 1024];
  gsize read;
  gboolean same;

  if (!file) {
    int saved = errno;
    g_set_error(error, G_FILE_ERROR, g_file_error_from_errno(saved), "%s: %s", path, g_strerror(saved));
    g_checksum_free(sha256);
    return FALSE;
  }
  while ((read = fread(buffer, 1, sizeof buffer, file)) > 0)
    g_checksum_update(sha256, buffer, read);
  same = !ferror(file) && g_ascii_strcasecmp(g_checksum_get_string(sha256), hex) == 0;
  fclose(file);
  g_checksum_free(sha256);
  return same;
}

/* Putting it in place --------------------------------------------------------------------------- */

gboolean install_appimage_swap(const char *appimage, const char *download, GError **error)
{
  char *folder = g_path_get_dirname(appimage), *temporary = g_build_filename(folder, ".t-code-update.AppImage", NULL);
  char *old = g_strconcat(appimage, ".old", NULL);
  GFile *from = g_file_new_for_path(download), *to = g_file_new_for_path(temporary);
  gboolean done = FALSE;

  /* next to the old one, so that the renames stay on one file system; copied whole before it counts */
  if (g_file_copy(from, to, G_FILE_COPY_OVERWRITE, NULL, NULL, NULL, error)) {
    if (g_chmod(temporary, 0755) != 0 || g_rename(appimage, old) != 0 || g_rename(temporary, appimage) != 0) {
      int saved = errno;
      g_set_error(error, G_FILE_ERROR, g_file_error_from_errno(saved), "%s: %s", appimage, g_strerror(saved));
      if (!g_file_test(appimage, G_FILE_TEST_EXISTS)) /* the first rename went through: put it back */
        g_rename(old, appimage);
      g_unlink(temporary);
    } else
      done = TRUE;
  }
  g_object_unref(from);
  g_object_unref(to);
  g_free(old);
  g_free(temporary);
  g_free(folder);
  return done;
}

void install_cleanup(const char *appimage)
{
  char *old;

  if (!appimage || !*appimage)
    return;
  old = g_strconcat(appimage, ".old", NULL);
  if (g_file_test(old, G_FILE_TEST_IS_REGULAR) && g_unlink(old) == 0)
    g_message("removed the AppImage the update replaced: %s", old);
  g_free(old);
}

static void add_step(GPtrArray *steps, const char *const *argv)
{
  g_ptr_array_add(steps, g_strdupv((char **)argv));
}

char **install_setup_argv(const char *setup)
{
  return g_strdupv(
      (char *[]){ (char *)setup, "/VERYSILENT", "/SUPPRESSMSGBOXES", "/NORESTART", "/TCODE_RESTART=1", NULL });
}

GPtrArray *install_steps(const Install *install, const char *file)
{
  GPtrArray *steps = g_ptr_array_new_with_free_func((GDestroyNotify)g_strfreev);
  char *folder = g_path_get_dirname(file);

  switch (install->kind) {
    case INSTALL_RPM: add_step(steps, (const char *const[]){ "pkexec", "dnf", "install", "-y", file, NULL }); break;
    case INSTALL_DEB: add_step(steps, (const char *const[]){ "pkexec", "apt-get", "install", "-y", file, NULL }); break;
    case INSTALL_XBPS: /* xbps installs from a repository: the file's folder becomes one */
      add_step(steps, (const char *const[]){ "xbps-rindex", "-a", file, NULL });
      add_step(steps, (const char *const[]){ "pkexec", "xbps-install", "-y", "-u", "-R", folder, PACKAGE_NAME, NULL });
      break;
    case INSTALL_PACMAN:
      add_step(steps, (const char *const[]){ "pkexec", "pacman", "-U", "--noconfirm", file, NULL });
      break;
    default: g_ptr_array_unref(steps); steps = NULL;
  }
  g_free(folder);
  return steps;
}

char *install_steps_text(GPtrArray *steps)
{
  GString *text = g_string_new(NULL);

  for (guint i = 0; steps && i < steps->len; i++) {
    char **argv = g_ptr_array_index(steps, i);

    if (i)
      g_string_append(text, " && ");
    for (char **word = argv; *word; word++) {
      char *quoted = strpbrk(*word, " '\"$\\") ? g_shell_quote(*word) : g_strdup(*word);

      g_string_append_printf(text, "%s%s", word == argv ? "" : " ", quoted);
      g_free(quoted);
    }
  }
  return g_string_free(text, FALSE);
}

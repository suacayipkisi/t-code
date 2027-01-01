/* Tests for src/update: version comparisons (update.c) and updating the way t-code was installed
 * (install.c), with fake package tools first on PATH. */
#include "update/update.h"

#include "editor/tabs.h"
#include "update/install.h"

#include "ed25519_sign.h"
#include "util.h"

#include <gio/gio.h>
#include <glib.h>
#include <glib/gstdio.h>
#include <string.h>
#include <sys/stat.h>
#ifndef G_OS_WIN32
#include <sys/utsname.h>
#endif
#include <unistd.h>

/* update.c reopens files alone after a restart from the editor's tabs; none here */
int tab_count(App *t G_GNUC_UNUSED)
{
  return 0;
}

Tab *tab_nth(App *t G_GNUC_UNUSED, int index G_GNUC_UNUSED)
{
  return NULL;
}

static void test_newer_version(void)
{
  /* Standard semver increments */
  g_assert_true(newer_version("0.3.0", "0.4.0"));
  g_assert_false(newer_version("0.4.0", "0.3.0"));
  g_assert_true(newer_version("0.3.0", "0.3.1"));
  g_assert_false(newer_version("0.3.1", "0.3.0"));
  g_assert_true(newer_version("0.9.9", "1.0.0"));
  g_assert_false(newer_version("1.0.0", "0.9.9"));

  /* Identical versions */
  g_assert_false(newer_version("0.3.0", "0.3.0"));
  g_assert_false(newer_version("1.0", "1.0"));

  /* Leading 'v' prefixes */
  g_assert_true(newer_version("0.3.0", "v0.4.0"));
  g_assert_false(newer_version("v0.4.0", "0.3.0"));
  g_assert_true(newer_version("v0.3.0", "v0.4.0"));
  g_assert_false(newer_version("v0.4.0", "v0.3.0"));

  /* Pre-release suffixes */
  g_assert_false(newer_version("0.3.0-rc1", "0.3.0"));
  g_assert_false(newer_version("0.3.0", "0.3.0-rc1"));
  g_assert_true(newer_version("0.3.0-rc1", "0.3.1"));
  g_assert_false(newer_version("0.5.7-preview2", "v0.5.7")); /* the Windows build of that release */
  g_assert_true(newer_version("0.5.7-preview2", "v0.5.8"));

  /* Varying component lengths */
  g_assert_true(newer_version("0.3", "0.4.0"));
  g_assert_true(newer_version("0.3.0", "0.3.0.1"));
  g_assert_false(newer_version("0.3.0.1", "0.3.0"));
}

/* "Check for Updates Now" says what it found when there is nothing to update to. */
static void test_check_message(void)
{
  char *message;

  g_assert_null(update_check_message("0.3.2", "v0.3.3")); /* the update window instead */
  message = update_check_message("0.3.2", "v0.3.2");
  g_assert_cmpstr(message, ==, "You have the latest release, t-code 0.3.2.");
  g_free(message);
  message = update_check_message("0.4.0", "v0.3.2"); /* a build from the source tree */
  g_assert_cmpstr(message, ==, "You have t-code 0.4.0, newer than the latest release (0.3.2).");
  g_free(message);
  message = update_check_message("0.3.2", NULL);
  g_assert_cmpstr(message, ==, "Could not check for updates: no answer from GitHub (offline?).");
  g_free(message);
}

/* SHA256SUMS.sig: the release key's signatures pass (this one made by tools/sign_release.py), anything
 * changed or signed by another key does not. */
static void test_sums_signed(void)
{
  const char *sums = "t-code release key check\n";
  const char *signature = "oBHlCFMKv17dug879AWK9R17Lzrs2xe73sTD0u/q0hJPnVe6OVXMrypFENEqQvq0bSkcvxjYCmVc7wv6CmBoCQ==";
  char *other = test_sign(sums, strlen(sums));

  g_assert_true(install_sums_signed(sums, strlen(sums), signature, RELEASE_PUBLIC_KEY));
  g_assert_false(install_sums_signed("t-code release key chock\n", strlen(sums), signature, RELEASE_PUBLIC_KEY));
  g_assert_false(install_sums_signed(sums, strlen(sums), other, RELEASE_PUBLIC_KEY)); /* the test key's */
  g_assert_true(install_sums_signed(sums, strlen(sums), other, TEST_REGISTRY_KEY));
  g_assert_false(install_sums_signed(sums, strlen(sums), "", RELEASE_PUBLIC_KEY));
  g_assert_false(install_sums_signed(sums, strlen(sums), "bm90IGEgc2lnbmF0dXJl", RELEASE_PUBLIC_KEY));
  g_assert_false(install_sums_signed(sums, strlen(sums), NULL, RELEASE_PUBLIC_KEY));
  g_free(other);
}

/* sha256sum's lines: the exact name only, text or binary mode, a stray \r. */
static void test_sums_lookup(void)
{
  const char *sums =
      "1111111111111111111111111111111111111111111111111111111111111111  t-code-0.5.4-x86_64.AppImage\n"
      "2222222222222222222222222222222222222222222222222222222222222222 *t-code-ide_0.5.4-1_amd64.deb\r\n"
      "ABCDEFabcdef0000000000000000000000000000000000000000000000000000  t-code-ide-0.5.4-1.fc45.x86_64.rpm\n"
      "short  t-code-ide-0.5.4-1-x86_64.pkg.tar.zst\n";
  char *hex;

  hex = install_sums_lookup(sums, "t-code-0.5.4-x86_64.AppImage");
  g_assert_cmpstr(hex, ==, "1111111111111111111111111111111111111111111111111111111111111111");
  g_free(hex);
  hex = install_sums_lookup(sums, "t-code-ide_0.5.4-1_amd64.deb");
  g_assert_cmpstr(hex, ==, "2222222222222222222222222222222222222222222222222222222222222222");
  g_free(hex);
  hex = install_sums_lookup(sums, "t-code-ide-0.5.4-1.fc45.x86_64.rpm");
  g_assert_cmpstr(hex, ==, "abcdefabcdef0000000000000000000000000000000000000000000000000000");
  g_free(hex);
  g_assert_null(install_sums_lookup(sums, "t-code-ide-0.5.4-1-x86_64.pkg.tar.zst")); /* not 64 digits */
  g_assert_null(install_sums_lookup(sums, "t-code-0.5.4-x86_64"));
  g_assert_null(install_sums_lookup(sums, "AppImage"));
  g_assert_null(install_sums_lookup("", "t-code-0.5.4-x86_64.AppImage"));
}

static void test_file_matches(void)
{
  char *dir = g_dir_make_tmp("t-code-update-XXXXXX", NULL), *path = write_at(dir, "file", "abc", -1, 0);
  char *missing = g_build_filename(dir, "missing", NULL);
  const char *abc = "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad";
  GError *error = NULL;

  g_assert_true(install_file_matches(path, abc, NULL));
  g_assert_true(install_file_matches(path, "BA7816BF8F01CFEA414140DE5DAE2223B00361A396177A9CB410FF61F20015AD", NULL));
  g_assert_false(
      install_file_matches(path, "0000000000000000000000000000000000000000000000000000000000000000", &error));
  g_assert_no_error(error);
  g_assert_false(install_file_matches(missing, abc, &error));
  g_assert_nonnull(error);
  g_clear_error(&error);
  g_unlink(path);
  g_rmdir(dir);
  g_free(missing);
  g_free(path);
  g_free(dir);
}

#ifndef G_OS_WIN32
/* The AppImage swap: the new file in place and executable, the old one kept as .old until the next start. */
static void test_appimage_swap(void)
{
  char *dir = g_dir_make_tmp("t-code-update-XXXXXX", NULL), *apps = g_build_filename(dir, "Apps", NULL);
  char *appimage = write_at(apps, "t-code.AppImage", "old version", -1, 0755);
  char *download = write_at(dir, "t-code-0.5.4-x86_64.AppImage", "new version", -1, 0644);
  char *old = g_strconcat(appimage, ".old", NULL), *contents = NULL;
  GError *error = NULL;
  GStatBuf info;

  g_assert_true(install_appimage_swap(appimage, download, &error));
  g_assert_no_error(error);
  g_assert_true(g_file_get_contents(appimage, &contents, NULL, NULL));
  g_assert_cmpstr(contents, ==, "new version");
  g_free(contents);
  g_assert_cmpint(g_stat(appimage, &info), ==, 0);
  g_assert_cmpint(info.st_mode & 0777, ==, 0755);
  g_assert_true(g_file_get_contents(old, &contents, NULL, NULL));
  g_assert_cmpstr(contents, ==, "old version");
  g_free(contents);
  install_cleanup(appimage);
  g_assert_false(g_file_test(old, G_FILE_TEST_EXISTS));
  g_assert_true(g_file_test(appimage, G_FILE_TEST_EXISTS));
  install_cleanup(NULL);

  if (geteuid() != 0) { /* a folder it may not write: refused, the old AppImage untouched */
    g_chmod(apps, 0555);
    g_assert_false(install_appimage_swap(appimage, download, &error));
    g_assert_nonnull(error);
    g_clear_error(&error);
    g_chmod(apps, 0755);
    g_assert_true(g_file_get_contents(appimage, &contents, NULL, NULL));
    g_assert_cmpstr(contents, ==, "new version");
    g_free(contents);
  }
  g_unlink(appimage);
  g_unlink(download);
  g_rmdir(apps);
  g_rmdir(dir);
  g_free(old);
  g_free(download);
  g_free(appimage);
  g_free(apps);
  g_free(dir);
}
#endif

static void remove_tree(const char *dir)
{
  char *command = g_strdup_printf("rm -rf '%s'", dir);
  g_assert_true(g_spawn_command_line_sync(command, NULL, NULL, NULL, NULL));
  g_free(command);
}

#ifndef G_OS_WIN32
/* A fake package tool in bin: a shell script answering out (and exiting with status). */
static void fake_tool(const char *bin, const char *name, const char *out, int status)
{
  char *script = g_strdup_printf("#!/bin/sh\nprintf '%%s' '%s'\nexit %d\n", out, status);
  g_free(write_at(bin, name, script, -1, 0755));
  g_free(script);
}

/* install_detect() with only bin on PATH. */
static Install *detect_with(const char *bin, const char *exe)
{
  char *path = g_strdup(g_getenv("PATH"));
  Install *install;

  g_setenv("PATH", bin, TRUE);
  install = install_detect(exe);
  g_setenv("PATH", path, TRUE);
  g_free(path);
  return install;
}

static char *fresh_bin(const char *dir, const char *name)
{
  char *bin = g_build_filename(dir, name, NULL);
  g_mkdir_with_parents(bin, 0755);
  return bin;
}
#endif

#ifdef G_OS_WIN32
/* On Windows: the installer's when its uninstaller is in the folder above bin, else a build of its own. */
static void test_detect(void)
{
  char *dir = g_dir_make_tmp("t-code-update-XXXXXX", NULL);
  char *exe = write_at(dir, "bin/t-code.exe", "MZ", -1, 0), *uninstaller;
  Install *install = install_detect(exe);

  g_assert_cmpint(install->kind, ==, INSTALL_LOCAL); /* a folder build.sh made, unzipped */
  g_assert_cmpstr(install->exe, ==, exe);
  install_free(install);
  uninstaller = write_at(dir, "unins000.exe", "MZ", -1, 0);
  install = install_detect(exe);
  g_assert_cmpint(install->kind, ==, INSTALL_WINDOWS);
  g_assert_cmpstr(install->exe, ==, exe);
  install_free(install);
  remove_tree(dir);
  g_free(uninstaller);
  g_free(exe);
  g_free(dir);
}
#else
/* How t-code was installed: environment first, then the package that owns it and where it came from. */
static void test_detect(void)
{
  char *dir = g_dir_make_tmp("t-code-update-XXXXXX", NULL), *bin;
  const char *exe = "/usr/bin/t-code";
  Install *install;

  g_unsetenv("APPIMAGE");
  g_unsetenv("SNAP");
  g_unsetenv("FLATPAK_ID");

  bin = fresh_bin(dir, "none"); /* no package tool at all: a build of its own */
  install = detect_with(bin, exe);
  g_assert_cmpint(install->kind, ==, INSTALL_LOCAL);
  g_assert_cmpstr(install->exe, ==, exe);
  install_free(install);
  g_free(bin);

  g_setenv("APPIMAGE", "/home/me/Apps/t-code.AppImage", TRUE);
  install = detect_with(dir, exe);
  g_assert_cmpint(install->kind, ==, INSTALL_APPIMAGE);
  g_assert_cmpstr(install->exe, ==, "/home/me/Apps/t-code.AppImage");
  install_free(install);
  g_unsetenv("APPIMAGE");

  g_setenv("SNAP", "/snap/t-code-ide/12", TRUE);
  install = detect_with(dir, exe);
  g_assert_cmpint(install->kind, ==, INSTALL_REPOSITORY);
  g_assert_cmpstr(install->repository, ==, "the Snap Store");
  g_assert_cmpint(install->source, ==, SOURCE_SNAP);
  g_assert_cmpstr(install->source_url, ==, "https://api.snapcraft.io/v2/snaps/info/t-code-ide");
  g_assert_cmpstr(install->source_header, ==, "Snap-Device-Series: 16");
  install_free(install);
  g_unsetenv("SNAP");

  g_setenv("FLATPAK_ID", "io.github.suacayipkisi.tcode", TRUE);
  install = detect_with(dir, exe);
  g_assert_cmpint(install->kind, ==, INSTALL_REPOSITORY);
  g_assert_null(install->source_url); /* Flathub or a bundle: nothing to ask */
  install_free(install);
  g_unsetenv("FLATPAK_ID");

  bin = fresh_bin(dir, "rpm-file"); /* dnf install ./t-code-ide-….rpm */
  fake_tool(bin, "rpm", "t-code-ide", 0);
  fake_tool(bin, "dnf", "@commandline\n", 0);
  install = detect_with(bin, exe);
  g_assert_cmpint(install->kind, ==, INSTALL_RPM);
  install_free(install);
  g_free(bin);

  bin = fresh_bin(dir, "rpm-copr");
  fake_tool(bin, "rpm", "t-code-ide", 0);
  fake_tool(bin, "dnf", "copr:copr.fedorainfracloud.org:suacayipkisi:t-code-ide\n", 0);
  install = detect_with(bin, exe);
  g_assert_cmpint(install->kind, ==, INSTALL_REPOSITORY);
  g_assert_cmpstr(install->repository, ==, "Copr");
  g_assert_cmpstr(install->upgrade, ==, "sudo dnf upgrade");
  g_assert_cmpint(install->source, ==, SOURCE_COPR);
  g_assert_cmpstr(install->source_url, ==,
                  "https://copr.fedorainfracloud.org/api_3/package/?ownername=suacayipkisi&projectname=t-code-ide"
                  "&packagename=t-code-ide&with_latest_succeeded_build=true");
  install_free(install);
  g_free(bin);

  bin = fresh_bin(dir, "rpm-repo"); /* another dnf repository: no way to ask it */
  fake_tool(bin, "rpm", "t-code-ide", 0);
  fake_tool(bin, "dnf", "fedora\n", 0);
  install = detect_with(bin, exe);
  g_assert_cmpint(install->kind, ==, INSTALL_REPOSITORY);
  g_assert_cmpstr(install->repository, ==, "fedora");
  g_assert_null(install->source_url);
  install_free(install);
  g_free(bin);

  bin = fresh_bin(dir, "rpm-unowned"); /* make install into /usr/local on Fedora */
  fake_tool(bin, "rpm", "file /usr/local/bin/t-code is not owned by any package", 1);
  fake_tool(bin, "dnf", "@commandline\n", 0);
  install = detect_with(bin, "/usr/local/bin/t-code");
  g_assert_cmpint(install->kind, ==, INSTALL_LOCAL);
  install_free(install);
  g_free(bin);

  bin = fresh_bin(dir, "rpm-no-dnf"); /* owned, but nothing says where from: nothing is guessed */
  fake_tool(bin, "rpm", "t-code-ide", 0);
  install = detect_with(bin, exe);
  g_assert_cmpint(install->kind, ==, INSTALL_LOCAL);
  install_free(install);
  g_free(bin);

  bin = fresh_bin(dir, "deb-ppa");
  fake_tool(bin, "dpkg-query", "t-code-ide: /usr/bin/t-code", 0);
  fake_tool(bin, "apt-cache",
            "t-code-ide:\n  Installed: 0.5.3-1\n  Candidate: 0.5.3-1\n  Version table:\n *** 0.5.3-1 500\n"
            "        500 https://ppa.launchpadcontent.net/x/t-code/ubuntu noble/main amd64 Packages\n"
            "        100 /var/lib/dpkg/status\n     0.5.2-1 500\n        500 https://example.org noble/main\n",
            0);
  install = detect_with(bin, exe);
  g_assert_cmpint(install->kind, ==, INSTALL_REPOSITORY);
  g_assert_cmpstr(install->repository, ==, "the PPA");
  g_assert_cmpint(install->source, ==, SOURCE_APT);
  g_assert_cmpstr(install->source_url, ==,
                  "https://ppa.launchpadcontent.net/x/t-code/ubuntu/dists/noble/main/binary-amd64/Packages.gz");
  install_free(install);
  g_free(bin);

  bin = fresh_bin(dir, "deb-file"); /* an older version in a repository does not count */
  fake_tool(bin, "dpkg-query", "t-code-ide: /usr/bin/t-code", 0);
  fake_tool(bin, "apt-cache",
            "t-code-ide:\n  Installed: 0.5.3-1\n  Candidate: 0.5.3-1\n  Version table:\n *** 0.5.3-1 100\n"
            "        100 /var/lib/dpkg/status\n     0.5.2-1 500\n        500 https://example.org noble/main\n",
            0);
  install = detect_with(bin, exe);
  g_assert_cmpint(install->kind, ==, INSTALL_DEB);
  install_free(install);
  g_free(bin);

  bin = fresh_bin(dir, "pacman-file");
  /* -Qoq names the owner, -Si (the sync databases) knows nothing: installed with pacman -U */
  g_free(write_at(bin, "pacman", "#!/bin/sh\n[ \"$1\" = -Qoq ] && { printf t-code-ide; exit 0; }\nexit 1\n", -1, 0755));
  install = detect_with(bin, exe);
  g_assert_cmpint(install->kind, ==, INSTALL_PACMAN);
  install_free(install);
  g_free(bin);

  bin = fresh_bin(dir, "xbps-file");
  g_free(write_at(bin, "xbps-query",
                  "#!/bin/sh\n[ \"$1\" = -o ] && { printf 't-code-ide-0.5.3_1: /usr/bin/t-code'; exit 0; }\n"
                  "printf '/home/me/Downloads'\n",
                  -1, 0755));
  install = detect_with(bin, exe);
  g_assert_cmpint(install->kind, ==, INSTALL_XBPS);
  install_free(install);
  g_free(bin);

  remove_tree(dir);
  g_free(dir);
}
#endif

static GBytes *gzipped(const char *text)
{
  GConverter *zlib = G_CONVERTER(g_zlib_compressor_new(G_ZLIB_COMPRESSOR_FORMAT_GZIP, -1));
  GInputStream *memory = g_memory_input_stream_new_from_data(text, (gssize)strlen(text), NULL);
  GInputStream *in = g_converter_input_stream_new(memory, zlib);
  GOutputStream *out = g_memory_output_stream_new_resizable();
  GBytes *bytes;

  g_assert_cmpint(g_output_stream_splice(
                      out, in, G_OUTPUT_STREAM_SPLICE_CLOSE_SOURCE | G_OUTPUT_STREAM_SPLICE_CLOSE_TARGET, NULL, NULL),
                  >, 0);
  bytes = g_memory_output_stream_steal_as_bytes(G_MEMORY_OUTPUT_STREAM(out));
  g_object_unref(out);
  g_object_unref(in);
  g_object_unref(memory);
  g_object_unref(zlib);
  return bytes;
}

static char *source_version(InstallSource source, GBytes *answer)
{
  Install install = { .kind = INSTALL_REPOSITORY, .source = source };
  char *version = install_source_version(&install, answer);

  g_bytes_unref(answer);
  return version;
}

static GBytes *text_bytes(const char *text)
{
  return g_bytes_new(text, strlen(text));
}

/* Which version a repository's answer gives: Copr's API, an apt Packages.gz, the Snap Store's API. */
static void test_source_version(void)
{
  char *version;

  version = source_version(SOURCE_COPR, text_bytes("{\"builds\": {\"latest_succeeded\": {\"source_package\": "
                                                   "{\"name\": \"t-code-ide\", \"version\": \"0.5.4-1\"}}}}"));
  g_assert_cmpstr(version, ==, "0.5.4");
  g_free(version);
  g_assert_null(source_version(SOURCE_COPR, text_bytes("{\"builds\": {\"latest_succeeded\": null}}")));
  g_assert_null(source_version(SOURCE_COPR, text_bytes("<html>")));

  version = source_version(SOURCE_APT, gzipped("Package: other\nVersion: 9.9\n\n"
                                               "Package: t-code-ide\nArchitecture: amd64\nVersion: 1:0.5.4-1~noble1\n"
                                               "Depends: libgtk-4-1\n"));
  g_assert_cmpstr(version, ==, "0.5.4");
  g_free(version);
  g_assert_null(source_version(SOURCE_APT, gzipped("Package: other\nVersion: 9.9\n")));
  g_assert_null(source_version(SOURCE_APT, text_bytes("Package: t-code-ide\nVersion: 0.5.4\n"))); /* not gzip */

  version = source_version(
      SOURCE_SNAP,
      text_bytes("{\"channel-map\": [{\"channel\": {\"name\": \"edge\", \"architecture\": \"amd64\"}, "
                 "\"version\": \"0.6.0\"}, {\"channel\": {\"name\": \"stable\", \"architecture\": \"amd64\"}, "
                 "\"version\": \"0.5.4\"}]}"));
  g_assert_cmpstr(version, ==, "0.5.4");
  g_free(version);
  g_assert_null(source_version(SOURCE_SNAP, text_bytes("{\"channel-map\": []}")));

  g_assert_null(source_version(SOURCE_NONE, text_bytes("{}")));
  g_assert_null(source_version(SOURCE_COPR, text_bytes("")));
}

/* The release file each kind takes, among a release's real file names. */
static void test_wants(void)
{
  const char *names[] = { "t-code-0.5.4-x86_64.AppImage",
                          "t-code-0.5.4-x86_64.flatpak",
                          "t-code-ide-0.5.4-1-x86_64.pkg.tar.zst",
                          "t-code-ide-0.5.4-1.fc45.x86_64.rpm",
                          "t-code-ide-0.5.4_1.x86_64-musl.xbps",
                          "t-code-ide-0.5.4_1.x86_64.xbps",
                          "t-code-ide_0.5.4-1_amd64.deb",
                          "t-code-ide_0.5.4_amd64.snap",
                          "t-code-0.5.4-preview2-windows-x86_64-setup.exe",
                          "t-code-0.5.4-windows-x86_64.zip",
                          "SHA256SUMS",
                          "build-manifest.yaml" };
  struct {
    InstallKind kind;
    gboolean musl;
    const char *wanted;
  } cases[] = {
    { INSTALL_APPIMAGE, FALSE, "t-code-0.5.4-x86_64.AppImage" },
    { INSTALL_RPM, FALSE, "t-code-ide-0.5.4-1.fc45.x86_64.rpm" },
    { INSTALL_DEB, FALSE, "t-code-ide_0.5.4-1_amd64.deb" },
    { INSTALL_XBPS, FALSE, "t-code-ide-0.5.4_1.x86_64.xbps" },
    { INSTALL_XBPS, TRUE, "t-code-ide-0.5.4_1.x86_64-musl.xbps" },
    { INSTALL_PACMAN, FALSE, "t-code-ide-0.5.4-1-x86_64.pkg.tar.zst" },
    { INSTALL_WINDOWS, FALSE, "t-code-0.5.4-preview2-windows-x86_64-setup.exe" },
    { INSTALL_REPOSITORY, FALSE, NULL },
    { INSTALL_LOCAL, FALSE, NULL },
  };

  for (gsize c = 0; c < G_N_ELEMENTS(cases); c++) {
    Install install = { .kind = cases[c].kind, .musl = cases[c].musl };
    int count = 0;

    for (gsize n = 0; n < G_N_ELEMENTS(names); n++)
      if (install_wants(&install, names[n])) {
        g_assert_cmpstr(names[n], ==, cases[c].wanted);
        count++;
      }
    g_assert_cmpint(count, ==, cases[c].wanted ? 1 : 0);
  }

  /* a release with an .rpm for each Fedora: the one for this system's dist tag */
  Install fedora44 = { .kind = INSTALL_RPM, .dist = (char *)".fc44" };
  g_assert_true(install_wants(&fedora44, "t-code-ide-0.5.5-1.fc44.x86_64.rpm"));
  g_assert_false(install_wants(&fedora44, "t-code-ide-0.5.5-1.fc45.x86_64.rpm"));
  g_assert_false(install_wants(&fedora44, "t-code-ide-0.5.5-1.fc440.x86_64.rpm"));
}

/* The install commands, and the line the window shows before they run. */
static void test_steps(void)
{
  Install rpm = { .kind = INSTALL_RPM }, xbps = { .kind = INSTALL_XBPS }, appimage = { .kind = INSTALL_APPIMAGE };
  GPtrArray *steps;
  char *text;

  steps = install_steps(&rpm, "/home/me/.cache/t-code/updates/t-code-ide-0.5.4-1.fc45.x86_64.rpm");
  text = install_steps_text(steps);
  g_assert_cmpstr(text, ==, "pkexec dnf install -y /home/me/.cache/t-code/updates/t-code-ide-0.5.4-1.fc45.x86_64.rpm");
  g_free(text);
  g_ptr_array_unref(steps);

  steps = install_steps(&xbps, "/home/my name/u/t-code-ide-0.5.4_1.x86_64.xbps");
  g_assert_cmpuint(steps->len, ==, 2);
  text = install_steps_text(steps);
  g_assert_cmpstr(text, ==,
                  "xbps-rindex -a '/home/my name/u/t-code-ide-0.5.4_1.x86_64.xbps' && pkexec xbps-install -y -u -R"
                  " '/home/my name/u' t-code-ide");
  g_free(text);
  g_ptr_array_unref(steps);

  g_assert_null(install_steps(&appimage, "/x/t-code.AppImage"));

  /* Windows': no step while t-code runs, the installer once it closed, which starts it again */
  Install windows = { .kind = INSTALL_WINDOWS };
  g_assert_null(install_steps(&windows, "C:/u/t-code-0.5.4-windows-x86_64-setup.exe"));
  char **setup = install_setup_argv("C:/my name/t-code-0.5.4-windows-x86_64-setup.exe");
  text = g_strjoinv("|", setup);
  g_assert_cmpstr(text, ==,
                  "C:/my name/t-code-0.5.4-windows-x86_64-setup.exe|/VERYSILENT|/SUPPRESSMSGBOXES|/NORESTART"
                  "|/TCODE_RESTART=1");
  g_free(text);
  g_strfreev(setup);
}

/* Install shows only where it can work: a release file kind on x86_64, pkexec for packages. */
static void test_can_update(void)
{
  char *dir = g_dir_make_tmp("t-code-update-XXXXXX", NULL), *path = g_strdup(g_getenv("PATH"));
  Install rpm = { .kind = INSTALL_RPM }, appimage = { .kind = INSTALL_APPIMAGE }, repo = { .kind = INSTALL_REPOSITORY };
  Install windows = { .kind = INSTALL_WINDOWS };
#ifdef G_OS_WIN32
  gboolean x86 = g_strcmp0(g_getenv("PROCESSOR_ARCHITECTURE"), "AMD64") == 0 && !g_getenv("PROCESSOR_ARCHITEW6432");
#else
  struct utsname name;
  gboolean x86 = uname(&name) == 0 && strcmp(name.machine, "x86_64") == 0;
#endif

  g_setenv("PATH", dir, TRUE);
  g_assert_false(install_can_update(&rpm)); /* no pkexec */
  g_assert_cmpint(install_can_update(&appimage), ==, x86);
  g_assert_cmpint(install_can_update(&windows), ==, x86);
#ifndef G_OS_WIN32 /* no pkexec there, nor #! scripts to stand in for it */
  fake_tool(dir, "pkexec", "", 0);
  g_assert_cmpint(install_can_update(&rpm), ==, x86);
#endif
  g_assert_false(install_can_update(&repo));
  g_setenv("PATH", path, TRUE);
  remove_tree(dir);
  g_free(path);
  g_free(dir);
}

int main(int argc, char **argv)
{
  g_test_init(&argc, &argv, NULL);
  g_test_add_func("/update/newer-version", test_newer_version);
  g_test_add_func("/update/check-message", test_check_message);
  g_test_add_func("/update/sums-signed", test_sums_signed);
  g_test_add_func("/update/sums-lookup", test_sums_lookup);
  g_test_add_func("/update/file-matches", test_file_matches);
#ifndef G_OS_WIN32 /* no AppImage there */
  g_test_add_func("/update/appimage-swap", test_appimage_swap);
#endif
  g_test_add_func("/update/detect", test_detect);
  g_test_add_func("/update/source-version", test_source_version);
  g_test_add_func("/update/wants", test_wants);
  g_test_add_func("/update/steps", test_steps);
  g_test_add_func("/update/can-update", test_can_update);
  return g_test_run();
}

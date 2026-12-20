/*
 * Updating t-code the way it was installed (GLib / GIO only): whether a release is newer, how it was
 * installed, which release file fits that, whether the release's SHA256SUMS is signed with t-code's release
 * key and the file matches it, and the steps that put the new version in place. The update window
 * (update.c) runs them.
 */
#pragma once

#include <glib.h>

/* The key (Ed25519, base64) the maintainer signs each release's SHA256SUMS with, into SHA256SUMS.sig
 * (tools/sign_release.py). Not the plugin registry's key. */
#define RELEASE_PUBLIC_KEY "eIMJNb4rBDmJpPNFf1SbCTxs4ajxfV+lzeZ44K1NsGs="

typedef enum {
  INSTALL_LOCAL,      /* a build of its own (make install, build/t-code): the release page */
  INSTALL_REPOSITORY, /* Copr, a PPA, the Snap Store, Flathub: their package manager brings it */
  INSTALL_APPIMAGE,   /* the new AppImage replaces the old file, no root needed */
  INSTALL_RPM,        /* a release package, installed again through pkexec */
  INSTALL_DEB,
  INSTALL_XBPS,
  INSTALL_PACMAN,
  INSTALL_WINDOWS, /* the Windows installer's (its uninstaller beside bin\): the new one runs once t-code closed */
} InstallKind;

/* Where a repository says which version it has (Install.source_url), when t-code knows how to ask it. */
typedef enum {
  SOURCE_NONE,
  SOURCE_COPR, /* Copr's API: the package's latest build that succeeded */
  SOURCE_APT,  /* the repository's Packages.gz for this system's suite (the PPA) */
  SOURCE_SNAP, /* the Snap Store's API: the stable channel */
} InstallSource;

typedef struct {
  InstallKind kind;
  char *exe;        /* the program that starts the new version: $APPIMAGE, or t-code's own path */
  char *repository; /* INSTALL_REPOSITORY: who brings it ("Copr", "the PPA", "the Snap Store", ...) */
  char *upgrade;    /* INSTALL_REPOSITORY: the command that does ("sudo dnf upgrade"), or NULL */
  gboolean musl;    /* INSTALL_XBPS: Void's musl variant */
  char *dist;       /* INSTALL_RPM: this system's dist tag (".fc44"), whose release .rpm it takes; NULL: any */
  InstallSource source;
  char *source_url;    /* the https URL that answers which version the repository has, or NULL */
  char *source_header; /* an HTTP header to send with it ("Snap-Device-Series: 16"), or NULL */
} Install;

/* How the t-code at exe (its real path) was installed: $APPIMAGE, $SNAP, $FLATPAK_ID, then the package
 * that owns exe (rpm, dpkg, xbps, pacman) and where that package came from (dnf, apt-cache, xbps-query,
 * pacman); on Windows, the installer's when its uninstaller (unins000.exe) is in the folder above bin. Runs those programs and waits: call it from a thread. Free it with install_free(). */
Install *install_detect(const char *exe);
void install_free(Install *install);

/* The version (without epoch or release: "0.5.3") that the answer from install's source_url gives for
 * t-code's package, or NULL when it names none or cannot be read. Free it. */
char *install_source_version(const Install *install, GBytes *answer);

/* Whether the release file name is the one install takes (x86_64 only: no other is built); an .rpm only
 * for install's dist when it is known. */
gboolean install_wants(const Install *install, const char *name);

/* Whether install can update itself on this machine: a release file kind, on x86_64, with pkexec for the
 * packages. */
gboolean install_can_update(const Install *install);

/* Whether signature (base64) is key's (base64) over sums. */
gboolean install_sums_signed(const char *sums, gsize length, const char *signature, const char *key);

/* The sha256 (lowercase hex) that SHA256SUMS text gives for the file name, or NULL. Free it. */
char *install_sums_lookup(const char *sums, const char *name);

/* Whether the file at path has the sha256 hex (any case). FALSE with error when it cannot be read. */
gboolean install_file_matches(const char *path, const char *hex, GError **error);

/* The AppImage swap: the downloaded file is copied next to appimage, made executable and renamed over it;
 * the old file stays as appimage.old until install_cleanup() on the next start. */
gboolean install_appimage_swap(const char *appimage, const char *download, GError **error);

/* At start-up: the .old file of an AppImage that was replaced (the new one has started now). */
void install_cleanup(const char *appimage);

/* The Windows installer's command (NULL-terminated, free it): no questions, no reboot, and t-code started
 * again at its end (t-code.iss: /TCODE_RESTART=1). It runs once t-code has closed (update.c); it asks for
 * an administrator itself when t-code was installed for everyone. */
char **install_setup_argv(const char *setup);

/* The commands that install the downloaded package file, in turn (each a NULL-terminated argv; the ones
 * that need root start with pkexec). NULL for the kinds that do not install a package. */
GPtrArray *install_steps(const Install *install, const char *file);

/* The steps as one line for the window, before they run. Free it. */
char *install_steps_text(GPtrArray *steps);

/* Compares two version strings: TRUE when theirs is newer than ours. */
gboolean newer_version(const char *ours, const char *theirs);

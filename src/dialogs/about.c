/*
 * The About window (the header bar's menu, or "About t-code" in the command palette): GTK's own
 * GtkAboutDialog. Its System tab lists the libraries and the programs t-code runs, with their
 * versions, so a bug report can be pasted from it. The programs' versions come from running them
 * with --version asynchronously, filled in as they answer.
 */
#include "dialogs/about.h"

#include "application/i18n.h"
#include "application/identity.h"

#include <string.h>
#ifdef __GLIBC__
#include <gnu/libc-version.h>
#endif

#ifndef TCODE_VERSION /* set by the Makefile */
#define TCODE_VERSION "unknown"
#endif

/* GTK's own size leaves the credits and the system information in a small scrolled box. */
#define ABOUT_WIDTH 600
#define ABOUT_HEIGHT 640 /* fits a 768 pixel high screen */

static const char license[] =
#include "license.h"
    ;

static const char *const tools[] = { "clangd", "gdb", "git", "rg" };

typedef struct {
  GtkAboutDialog *dialog; /* weak: NULL once the window is closed */
  char *libraries;        /* the part known without running anything */
  char *answers[G_N_ELEMENTS(tools)];
} SystemInfo;

/* Fills the System tab: the libraries, then each program's version, or "…" while it has not
 * answered. */
static void show_system_info(SystemInfo *info)
{
  GString *text = g_string_new(info->libraries);

  g_string_append_printf(text, "\n%s\n", _("Programs"));
  for (size_t i = 0; i < G_N_ELEMENTS(tools); i++)
    g_string_append_printf(text, "  %-8s %s\n", tools[i], info->answers[i] ? info->answers[i] : "…");
  gtk_about_dialog_set_system_information(info->dialog, text->str);
  g_string_free(text, TRUE);
}

/* Frees what the last reference to a SystemInfo held (g_atomic_rc_box_release_full). */
static void system_info_clear(gpointer data)
{
  SystemInfo *info = data;

  if (info->dialog)
    g_object_remove_weak_pointer(G_OBJECT(info->dialog), (gpointer *)&info->dialog);
  g_free(info->libraries);
  for (size_t i = 0; i < G_N_ELEMENTS(tools); i++)
    g_free(info->answers[i]);
}

/* Drops a reference; the window and every running --version hold one. */
static void system_info_unref(SystemInfo *info)
{
  g_atomic_rc_box_release_full(info, system_info_clear);
}

typedef struct {
  SystemInfo *info;
  size_t tool;
} Query;

/* A program answered --version (or failed): its version goes into the System tab, if the window is
 * still open. */
static void on_version(GObject *source, GAsyncResult *result, gpointer data)
{
  Query *query = data;
  SystemInfo *info = query->info;
  char *out = NULL;

  if (g_subprocess_communicate_utf8_finish(G_SUBPROCESS(source), result, &out, NULL, NULL) && out) {
    /* The first line from its first word that starts with a digit: "clangd version 21.1.8 (…)",
         * "Version: 2.0.15" and "ripgrep 15.2.0 (rev …)" all start at the version. */
    char *line = g_strstrip(g_strndup(out, strcspn(out, "\n")));
    const char *version = line;

    while (*version && !(g_ascii_isdigit(*version) && (version == line || version[-1] == ' ')))
      version++;
    info->answers[query->tool] = g_strdup(*version ? version : line);
    g_free(line);
  } else {
    info->answers[query->tool] = g_strdup(_("not found"));
  }
  g_free(out);
  if (info->dialog)
    show_system_info(info);
  system_info_unref(info);
  g_free(query);
}

/* Runs "<tool> --version" in the background; on_version takes the answer. */
static void ask_version(SystemInfo *info, size_t tool)
{
  GSubprocess *process = g_subprocess_new(G_SUBPROCESS_FLAGS_STDOUT_PIPE | G_SUBPROCESS_FLAGS_STDERR_SILENCE, NULL,
                                          tools[tool], "--version", NULL);
  Query *query;

  if (!process) {
    info->answers[tool] = g_strdup(_("not found"));
    return;
  }
  query = g_new(Query, 1);
  *query = (Query){ g_atomic_rc_box_acquire(info), tool };
  g_subprocess_communicate_utf8_async(process, NULL, NULL, on_version, query);
  g_object_unref(process);
}

/* Asks all of them; data: a reference to the SystemInfo, dropped here. */
static gboolean ask_versions(gpointer data)
{
  SystemInfo *info = data;

  for (size_t i = 0; info->dialog && i < G_N_ELEMENTS(tools); i++)
    ask_version(info, i);
  if (info->dialog)
    show_system_info(info);
  system_info_unref(info);
  return G_SOURCE_REMOVE;
}

/* The part of the System tab known without running anything: t-code's own paths and the library
 * versions. */
static char *libraries(App *t)
{
  /* clang-format off */
  return g_strdup_printf("t-code %s\n"
                         "  %-12s  %s\n"
                         "\n"
                         "%s\n"
                         "  GTK            %u.%u.%u\n"
                         "  GtkSourceView  %u.%u.%u\n"
                         "  VTE            %u.%u.%u\n"
                         "  GLib           %u.%u.%u\n"
#ifdef __GLIBC__
                         "  glibc          %s\n",
#else
                         "  C library      %s\n",
#endif
                         TCODE_VERSION, _("styles"), t->paths.styles, _("Libraries"),
                         gtk_get_major_version(), gtk_get_minor_version(), gtk_get_micro_version(),
                         gtk_source_get_major_version(), gtk_source_get_minor_version(), gtk_source_get_micro_version(),
                         vte_get_major_version(), vte_get_minor_version(), vte_get_micro_version(),
                         glib_major_version, glib_minor_version, glib_micro_version,
#ifdef __GLIBC__
                         gnu_get_libc_version()
#else
                         _("not glibc (musl)")
#endif
  );
  /* clang-format on */
}

static GtkStack *find_stack(GtkWidget *root)
{
  if (GTK_IS_STACK(root))
    return GTK_STACK(root);
  for (GtkWidget *c = gtk_widget_get_first_child(root); c; c = gtk_widget_get_next_sibling(c)) {
    GtkStack *found = find_stack(c);
    if (found)
      return found;
  }
  return NULL;
}

/* Inserts the "Telemetry" tab between License and System in GtkAboutDialog's internal stack. */
static void add_telemetry_tab(GtkWidget *dialog)
{
  GtkStack *stack = find_stack(dialog);
  GtkWidget *box, *label, *sys;

  if (!stack) { /* GTK built the window otherwise (tests/test_about.c notices) */
    g_debug("the About window has no page stack: no Telemetry page");
    return;
  }
  box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
  gtk_widget_set_margin_start(box, 24);
  gtk_widget_set_margin_end(box, 24);
  gtk_widget_set_valign(box, GTK_ALIGN_CENTER);
  label = gtk_label_new(_("Telemetry? Never heard of such a thing. This app is just a tool. "
                          "We do not collect any information under any circumstances. Only the update check (it can be "
                          "turned off in Settings) and the plugin registry (when you browse it) contact GitHub, and "
                          "they send nothing about you."));
  gtk_label_set_wrap(GTK_LABEL(label), TRUE);
  gtk_label_set_justify(GTK_LABEL(label), GTK_JUSTIFY_CENTER);
  gtk_box_append(GTK_BOX(box), label);

  sys = gtk_stack_get_child_by_name(stack, "system");
  if (sys) {
    char *title = g_strdup(gtk_stack_page_get_title(gtk_stack_get_page(stack, sys)));
    g_object_ref(sys);
    gtk_stack_remove(stack, sys);
    gtk_stack_add_titled(stack, box, "telemetry", _("Telemetry"));
    gtk_stack_add_titled(stack, sys, "system", title ? title : _("System"));
    g_object_unref(sys);
    g_free(title);
  } else {
    gtk_stack_add_titled(stack, box, "telemetry", _("Telemetry"));
  }
}

void show_about(App *t)
{
  static GtkWidget *window;
  static const char *const authors[] = { "suacayipkisi https://github.com/suacayipkisi", NULL };
  static const char *const built_on[] = {
    "clangd https://clangd.llvm.org",
    "GDB https://www.sourceware.org/gdb",
    "GTK https://www.gtk.org",
    "GtkSourceView https://gitlab.gnome.org/GNOME/gtksourceview",
    "VTE https://gitlab.gnome.org/GNOME/vte",
    "md4c https://github.com/mity/md4c",
    "Cascadia Code https://github.com/microsoft/cascadia-code",
    NULL,
  };
  SystemInfo *info;

  if (window) {
    gtk_window_present(GTK_WINDOW(window));
    return;
  }
  /* clang-format off */
  window = g_object_new(GTK_TYPE_ABOUT_DIALOG,
                        "transient-for", t->window,
                        "modal", TRUE,
                        "default-width", ABOUT_WIDTH,
                        "default-height", ABOUT_HEIGHT,
                        "program-name", TCODE_DISPLAY_NAME,
                        "version", TCODE_VERSION,
                        "logo-icon-name", TCODE_APP_ID,
                        "comments", _("A lightweight C/C++ IDE:\n"
                                    "a file manager, editor tabs and a shell, sharing language servers"),
                        "website", "https://github.com/suacayipkisi/t-code",
                        "website-label", "github.com/suacayipkisi/t-code",
                        "copyright", "© 2026 suacayipkisi",
                        "license", license,
                        "wrap-license", TRUE,
                        "authors", authors,
                        NULL);
  /* clang-format on */
  gtk_about_dialog_add_credit_section(GTK_ABOUT_DIALOG(window), _("Built on"), (const char **)built_on);
  g_object_add_weak_pointer(G_OBJECT(window), (gpointer *)&window);

  info = g_atomic_rc_box_new0(SystemInfo);
  info->dialog = GTK_ABOUT_DIALOG(window);
  g_object_add_weak_pointer(G_OBJECT(window), (gpointer *)&info->dialog);
  info->libraries = libraries(t);
  show_system_info(info);
  add_telemetry_tab(window);
  gtk_window_present(GTK_WINDOW(window));
  g_idle_add_full(G_PRIORITY_LOW, ask_versions, info, NULL); /* once the window shows; it takes info */
}

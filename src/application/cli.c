/*
 * The command line (see application.h).
 */
#include "application/application.h"

#include "application/identity.h"
#include "project/run/programs.h"

#include <gio/gunixsocketaddress.h>
#include <string.h>

#ifndef TCODE_VERSION /* set by the Makefile */
#define TCODE_VERSION "unknown"
#endif

static gboolean new_window, welcome, project, preview;

gboolean cli_new_window(void)
{
  return new_window;
}

gboolean cli_welcome(void)
{
  return welcome;
}

gboolean cli_project(void)
{
  return project;
}

gboolean cli_preview(void)
{
  return preview;
}

/* --send "<command> <arg>": one request to the t-code whose shell this runs in ($TCODE_SOCKET), ended
 * with a NUL (a path may hold a line break). The build for debugging ends with it (project/run.c). */
static int send_request(const char *request)
{
  const char *path = g_getenv("TCODE_SOCKET");
  GSocketClient *client = g_socket_client_new();
  GSocketAddress *address = path ? g_unix_socket_address_new(path) : NULL;
  GError *error = NULL;
  GSocketConnection *conn =
      address ? g_socket_client_connect(client, G_SOCKET_CONNECTABLE(address), NULL, &error) : NULL;
  gboolean ok = conn && g_output_stream_write_all(g_io_stream_get_output_stream(G_IO_STREAM(conn)), request,
                                                  strlen(request) + 1, NULL, NULL, &error);

  if (!ok)
    g_printerr("t-code --send: %s\n", error ? error->message : "TCODE_SOCKET is not set (run it in t-code's shell)");
  g_clear_error(&error);
  g_clear_object(&conn);
  g_clear_object(&address);
  g_object_unref(client);
  return ok ? 0 : 1;
}

static int on_local_options(GApplication *app G_GNUC_UNUSED, GVariantDict *options, gpointer data G_GNUC_UNUSED)
{
  const char *request = NULL;

  if (g_variant_dict_contains(options, "version")) {
    g_print(TCODE_NAME " %s\n", TCODE_VERSION);
    return 0;
  }
  if (g_variant_dict_lookup(options, "send", "&s", &request))
    return send_request(request);
  /* for the scripts Build / Run / F5 run on Windows (project/run/batch.c) */
  if (g_variant_dict_lookup(options, "find-program", "^&ay", &request) ||
      g_variant_dict_contains(options, "cargo-program")) {
    char *program = request ? programs_find(request) : programs_cargo(stdin, stderr);
    if (program)
      g_print("%s\n", program);
    g_free(program);
    return program ? 0 : 1;
  }
  new_window = g_variant_dict_contains(options, "new-window");
  welcome = g_variant_dict_contains(options, "welcome");
  project = g_variant_dict_contains(options, "project");
  preview = g_variant_dict_contains(options, "preview");
  return -1;
}

/* A file named like "notes:draft.md" or "qwen3.5:9b.md" reads to GIO as a URI with the scheme "notes"
 * or "qwen3.5", which has no local path: such a name is given as "./name". Names with "://" stay URIs. */
static char *local_name(const char *arg)
{
  const char *colon = strchr(arg, ':');

  if (!colon || arg[0] == '/' || strstr(arg, "://"))
    return g_strdup(arg);
  return g_strconcat("./", arg, NULL);
}

char **cli_spelled(int argc, char **argv)
{
  char **spelled = g_new0(char *, argc + 1);
  gboolean names_only = FALSE;

  for (int i = 0; i < argc; i++) {
    const char *arg = argv[i];
    gboolean value = i > 0 && strcmp(argv[i - 1], "--send") == 0; /* the request, not a file */

    if (i == 0 || value || (!names_only && arg[0] == '-'))
      spelled[i] = g_strdup(strcmp(arg, "-project") == 0   ? "--project"
                            : strcmp(arg, "-preview") == 0 ? "--preview"
                                                           : arg);
    else
      spelled[i] = local_name(arg);
    names_only = names_only || (i > 0 && !value && strcmp(arg, "--") == 0);
  }
  return spelled;
}

void cli_add_options(GApplication *app)
{
  g_application_add_main_option(app, "version", 'v', G_OPTION_FLAG_NONE, G_OPTION_ARG_NONE, "Show the version and exit",
                                NULL);
  g_application_add_main_option(app, "new-window", 0, G_OPTION_FLAG_NONE, G_OPTION_ARG_NONE,
                                "Open another window that asks for a folder; with none open, the last project", NULL);
  g_application_add_main_option(app, "welcome", 0, G_OPTION_FLAG_HIDDEN, G_OPTION_ARG_NONE,
                                "Ask for a folder (what Close Project starts)", NULL);
  g_application_add_main_option(app, "project", 0, G_OPTION_FLAG_NONE, G_OPTION_ARG_NONE,
                                "With files only: their folder opens as the project (also -project)", NULL);
  g_application_add_main_option(app, "preview", 0, G_OPTION_FLAG_NONE, G_OPTION_ARG_NONE,
                                "Markdown, HTML and SVG files open as their previews (also -preview)", NULL);
  g_application_add_main_option(app, "send", 0, G_OPTION_FLAG_NONE, G_OPTION_ARG_STRING,
                                "Send a request to the t-code this runs in", "\"COMMAND ARG\"");
  g_application_add_main_option(app, "find-program", 0, G_OPTION_FLAG_HIDDEN, G_OPTION_ARG_FILENAME,
                                "Print the program a build made in DIR", "DIR");
  g_application_add_main_option(app, "cargo-program", 0, G_OPTION_FLAG_HIDDEN, G_OPTION_ARG_NONE,
                                "Print the program in cargo's JSON lines on stdin", NULL);
  g_signal_connect(app, "handle-local-options", G_CALLBACK(on_local_options), NULL);
}

/*
 * VTE's API on Windows (see vte-win32.h): a read-only text view showing a program's output, the
 * program started with pipes through GSubprocess. Keys typed go into a line that Enter sends to the
 * program, as a console with line input would.
 */
#include <gtk/gtk.h>
#ifdef G_OS_WIN32

#include "platform/vte-win32.h"
#include "platform/win32.h"

#include <string.h>
#include <windows.h>

struct _VteRegex {
  GRegex *regex;
  int refs;
};

struct _VteTerminal {
  GtkWidget parent;
  GtkWidget *scroll;
  GtkTextView *view;
  GtkTextBuffer *buffer;
  GtkCssProvider *css;
  char *css_class;
  PangoFontDescription *font;
  double scale;
  GdkRGBA fg, bg;
  GSubprocess *proc;
  GOutputStream *in;
  GCancellable *cancel;
  GString *line;    /* typed, not sent yet */
  GByteArray *rest; /* the start of a UTF-8 character the program has not finished writing */
  int escape;       /* where feed() is in an escape sequence: see feed_text() */
  GPtrArray *regexes;
};

G_DEFINE_FINAL_TYPE(VteTerminal, vte_terminal, GTK_TYPE_WIDGET)

enum { CHILD_EXITED, N_SIGNALS };
static guint signals[N_SIGNALS];

/* Look ------------------------------------------------------------------------------------------- */

static char *rgba_css(const GdkRGBA *c)
{
  return g_strdup_printf("rgba(%d,%d,%d,%g)", (int)(c->red * 255), (int)(c->green * 255), (int)(c->blue * 255),
                         c->alpha);
}

static void update_css(VteTerminal *term)
{
  const char *family = term->font ? pango_font_description_get_family(term->font) : NULL;
  int size = term->font ? pango_font_description_get_size(term->font) : 0;
  double points = (size > 0 ? (double)size / PANGO_SCALE : 10.0) * (term->scale > 0 ? term->scale : 1.0);
  char *fg = rgba_css(&term->fg), *bg = rgba_css(&term->bg);
  char *css = g_strdup_printf(".%s text { color: %s; background-color: %s; }\n"
                              ".%s { font-family: %s, monospace; font-size: %.1fpt; background-color: %s; }\n",
                              term->css_class, fg, bg, term->css_class, family ? family : "monospace", points, bg);

  gtk_css_provider_load_from_string(term->css, css);
  g_free(css);
  g_free(fg);
  g_free(bg);
}

void vte_terminal_set_font(VteTerminal *term, const PangoFontDescription *font_desc)
{
  if (term->font)
    pango_font_description_free(term->font);
  term->font = font_desc ? pango_font_description_copy(font_desc) : NULL;
  update_css(term);
}

void vte_terminal_set_font_scale(VteTerminal *term, double scale)
{
  term->scale = scale;
  update_css(term);
}

void vte_terminal_set_colors(VteTerminal *term, const GdkRGBA *foreground, const GdkRGBA *background,
                             const GdkRGBA *palette G_GNUC_UNUSED, gsize palette_size G_GNUC_UNUSED)
{
  if (foreground)
    term->fg = *foreground;
  if (background)
    term->bg = *background;
  update_css(term);
}

void vte_terminal_set_scrollback_lines(VteTerminal *term G_GNUC_UNUSED, glong lines G_GNUC_UNUSED)
{
}
void vte_terminal_set_mouse_autohide(VteTerminal *term G_GNUC_UNUSED, gboolean setting G_GNUC_UNUSED)
{
}
void vte_terminal_set_clear_background(VteTerminal *term G_GNUC_UNUSED, gboolean setting G_GNUC_UNUSED)
{
}

void vte_terminal_set_context_menu_model(VteTerminal *term, GMenuModel *model)
{
  gtk_text_view_set_extra_menu(term->view, model);
}

/* Output ----------------------------------------------------------------------------------------- */

static void scroll_to_end(VteTerminal *term)
{
  GtkTextIter end;

  gtk_text_buffer_get_end_iter(term->buffer, &end);
  gtk_text_buffer_place_cursor(term->buffer, &end);
  gtk_text_view_scroll_mark_onscreen(term->view, gtk_text_buffer_get_insert(term->buffer));
}

/* Appends text (UTF-8) without its escape sequences: CSI (ESC [ ... final byte), OSC (ESC ] ... BEL
 * or ESC \) and two-byte ones. \r\n becomes \n; a lone \r and other control characters are left out. */
static void feed_text(VteTerminal *term, const char *text, gsize len)
{
  GString *out = g_string_sized_new(len);
  enum { PLAIN, ESC, CSI, OSC, OSC_ESC };

  for (gsize i = 0; i < len; i++) {
    unsigned char c = (unsigned char)text[i];
    switch (term->escape) {
      case ESC: term->escape = c == '[' ? CSI : c == ']' ? OSC : PLAIN; continue;
      case CSI:
        if (c >= 0x40 && c <= 0x7e)
          term->escape = PLAIN;
        continue;
      case OSC: term->escape = c == 7 ? PLAIN : c == 0x1b ? OSC_ESC : OSC; continue;
      case OSC_ESC: term->escape = PLAIN; continue;
    }
    if (c == 0x0c) { /* form feed: cls */
      g_string_truncate(out, 0);
      gtk_text_buffer_set_text(term->buffer, "", 0);
    } else     if (c == 0x1b)
      term->escape = ESC;
    else if (c == '\n' || c == '\t' || c >= 0x20)
      g_string_append_c(out, (char)c);
  }
  if (out->len) {
    GtkTextIter end;
    gtk_text_buffer_get_end_iter(term->buffer, &end);
    gtk_text_buffer_insert(term->buffer, &end, out->str, (int)out->len);
    scroll_to_end(term);
  }
  g_string_free(out, TRUE);
}

/* Bytes from the program: UTF-8, else the console's code page (cmd's own messages). */
static void feed_bytes(VteTerminal *term, const char *data, gsize len)
{
  g_byte_array_append(term->rest, (const guint8 *)data, (guint)len);

  const char *bytes = (const char *)term->rest->data, *valid_end;
  gsize n = term->rest->len;
  if (g_utf8_validate_len(bytes, n, &valid_end) || n - (gsize)(valid_end - bytes) < 4) {
    gsize good = (gsize)(valid_end - bytes);
    /* an unfinished character at the end waits for the rest of it */
    if (good < n && g_utf8_get_char_validated(valid_end, (gssize)(n - good)) == (gunichar)-2) {
      feed_text(term, bytes, good);
      g_byte_array_remove_range(term->rest, 0, (guint)good);
      return;
    }
    if (good == n) {
      feed_text(term, bytes, n);
      g_byte_array_set_size(term->rest, 0);
      return;
    }
  }
  char *codepage = g_strdup_printf("CP%u", GetOEMCP());
  char *utf8 = g_convert(bytes, (gssize)n, "UTF-8", codepage, NULL, NULL, NULL);
  if (utf8) {
    feed_text(term, utf8, strlen(utf8));
    g_free(utf8);
  } else {
    char *valid = g_utf8_make_valid(bytes, (gssize)n);
    feed_text(term, valid, strlen(valid));
    g_free(valid);
  }
  g_free(codepage);
  g_byte_array_set_size(term->rest, 0);
}

void vte_terminal_feed(VteTerminal *term, const char *data, gssize length)
{
  feed_bytes(term, data, length < 0 ? strlen(data) : (gsize)length);
}

void vte_terminal_reset(VteTerminal *term, gboolean clear_tabstops G_GNUC_UNUSED, gboolean clear_history G_GNUC_UNUSED)
{
  gtk_text_buffer_set_text(term->buffer, "", 0);
  g_string_truncate(term->line, 0);
  term->escape = 0;
}

/* Input ------------------------------------------------------------------------------------------ */

static void erase_char(VteTerminal *term);

void vte_terminal_feed_child(VteTerminal *term, const char *text, gssize length)
{
  if (!term->in)
    return;
  gsize len = length < 0 ? strlen(text) : (gsize)length;
  /* a line ends with \r\n for Windows programs; a lone \x0c (Ctrl+L) clears the view instead */
  if (len == 1 && text[0] == '\x0c') {
    vte_terminal_reset(term, TRUE, TRUE);
    return;
  }
  /* Ctrl+U (t-code sends it before a command): the half-typed line goes; cmd has no such key */
  if (memchr(text, 0x15, len)) {
    while (term->line->len)
      erase_char(term);
  }
  GString *s = g_string_new_len(text, (gssize)len);
  g_string_replace(s, "\x15", "", 0);
  g_string_replace(s, "\r\n", "\n", 0);
  g_string_replace(s, "\r", "\n", 0);
  g_string_replace(s, "\n", "\r\n", 0);
  g_output_stream_write_all(term->in, s->str, s->len, NULL, NULL, NULL);
  g_output_stream_flush(term->in, NULL, NULL);
  g_string_free(s, TRUE);
}

static void type_text(VteTerminal *term, const char *text)
{
  GtkTextIter end;

  g_string_append(term->line, text);
  gtk_text_buffer_get_end_iter(term->buffer, &end);
  gtk_text_buffer_insert(term->buffer, &end, text, -1);
  scroll_to_end(term);
}

/* Enter sends the line typed: the program echoes it (cmd does), so the typed copy is taken away. */
static void send_line(VteTerminal *term)
{
  GtkTextIter start, end;
  glong chars = g_utf8_strlen(term->line->str, (gssize)term->line->len);

  gtk_text_buffer_get_end_iter(term->buffer, &end);
  start = end;
  gtk_text_iter_backward_chars(&start, (int)chars);
  gtk_text_buffer_delete(term->buffer, &start, &end);
  g_string_append(term->line, "\n");
  vte_terminal_feed_child(term, term->line->str, (gssize)term->line->len);
  g_string_truncate(term->line, 0);
}

static void erase_char(VteTerminal *term)
{
  if (!term->line->len)
    return;
  const char *last = g_utf8_find_prev_char(term->line->str, term->line->str + term->line->len);
  g_string_truncate(term->line, last ? (gsize)(last - term->line->str) : 0);
  GtkTextIter start, end;
  gtk_text_buffer_get_end_iter(term->buffer, &end);
  start = end;
  gtk_text_iter_backward_char(&start);
  gtk_text_buffer_delete(term->buffer, &start, &end);
}

static void paste_done(GObject *source, GAsyncResult *result, gpointer data)
{
  VteTerminal *term = data;
  char *text = gdk_clipboard_read_text_finish(GDK_CLIPBOARD(source), result, NULL);

  if (text) {
    char **lines = g_strsplit(text, "\n", -1);
    for (int i = 0; lines[i]; i++) {
      g_strchomp(lines[i]);
      type_text(term, lines[i]);
      if (lines[i + 1])
        send_line(term);
    }
    g_strfreev(lines);
    g_free(text);
  }
  g_object_unref(term);
}

void vte_terminal_paste_clipboard(VteTerminal *term)
{
  gdk_clipboard_read_text_async(gtk_widget_get_clipboard(GTK_WIDGET(term)), NULL, paste_done, g_object_ref(term));
}

void vte_terminal_copy_clipboard_format(VteTerminal *term, VteFormat format G_GNUC_UNUSED)
{
  g_signal_emit_by_name(term->view, "copy-clipboard");
}

void vte_terminal_select_all(VteTerminal *term)
{
  g_signal_emit_by_name(term->view, "select-all", TRUE);
}

static gboolean on_key(GtkEventControllerKey *key G_GNUC_UNUSED, guint keyval, guint keycode G_GNUC_UNUSED,
                       GdkModifierType state, VteTerminal *term)
{
  gboolean ctrl = (state & GDK_CONTROL_MASK) != 0;

  if (ctrl && (keyval == GDK_KEY_c || keyval == GDK_KEY_C)) {
    if (gtk_text_buffer_get_has_selection(term->buffer))
      vte_terminal_copy_clipboard_format(term, VTE_FORMAT_TEXT);
    else if (term->proc) /* no console to send Ctrl+C to: what the shell runs is ended */
      win32_kill_children(atoi(g_subprocess_get_identifier(term->proc)));
    return TRUE;
  }
  if (ctrl && (keyval == GDK_KEY_v || keyval == GDK_KEY_V)) {
    vte_terminal_paste_clipboard(term);
    return TRUE;
  }
  if (ctrl && (keyval == GDK_KEY_l || keyval == GDK_KEY_L)) {
    vte_terminal_reset(term, TRUE, TRUE);
    vte_terminal_feed_child(term, "\n", 1);
    return TRUE;
  }
  if (ctrl || (state & GDK_ALT_MASK))
    return FALSE; /* the window's shortcuts */
  switch (keyval) {
    case GDK_KEY_Return:
    case GDK_KEY_KP_Enter: send_line(term); return TRUE;
    case GDK_KEY_BackSpace: erase_char(term); return TRUE;
    case GDK_KEY_Tab: type_text(term, "\t"); return TRUE;
  }
  gunichar c = gdk_keyval_to_unicode(keyval);
  if (c >= 0x20 && c != 0x7f) {
    char buf[8];
    buf[g_unichar_to_utf8(c, buf)] = '\0';
    type_text(term, buf);
    return TRUE;
  }
  return FALSE;
}

/* The program ------------------------------------------------------------------------------------ */

static void read_more(VteTerminal *term);

static void read_done(GObject *source, GAsyncResult *result, gpointer data)
{
  VteTerminal *term = data;
  GBytes *bytes = g_input_stream_read_bytes_finish(G_INPUT_STREAM(source), result, NULL);

  if (bytes && g_bytes_get_size(bytes) > 0 && !g_cancellable_is_cancelled(term->cancel)) {
    gsize n;
    const char *p = g_bytes_get_data(bytes, &n);
    feed_bytes(term, p, n);
    read_more(term);
  }
  if (bytes)
    g_bytes_unref(bytes);
  g_object_unref(term);
}

static void read_more(VteTerminal *term)
{
  g_input_stream_read_bytes_async(g_subprocess_get_stdout_pipe(term->proc), 4096, G_PRIORITY_DEFAULT, term->cancel,
                                  read_done, g_object_ref(term));
}

static void wait_done(GObject *source, GAsyncResult *result, gpointer data)
{
  VteTerminal *term = data;
  GSubprocess *proc = G_SUBPROCESS(source);
  gboolean ok = g_subprocess_wait_finish(proc, result, NULL);

  if (ok && term->proc == proc) {
    int status = g_subprocess_get_if_exited(proc) ? g_subprocess_get_exit_status(proc) : 1;
    g_clear_object(&term->in);
    g_clear_object(&term->proc);
    g_signal_emit(term, signals[CHILD_EXITED], 0, status);
  }
  g_object_unref(term);
}

/* A Unix shell's path ($SHELL from Git Bash or MSYS2: /usr/bin/bash) is looked up by its name. */
static char *program_path(const char *program)
{
  if (program[0] != '/')
    return g_strdup(program);
  char *name = g_path_get_basename(program);
  char *found = g_find_program_in_path(name);
  g_free(name);
  return found ? found : g_strdup(program);
}

void vte_terminal_spawn_async(VteTerminal *term, VtePtyFlags pty_flags G_GNUC_UNUSED, const char *working_directory,
                              char **argv, char **envv, GSpawnFlags spawn_flags G_GNUC_UNUSED,
                              GSpawnChildSetupFunc child_setup G_GNUC_UNUSED, gpointer child_setup_data G_GNUC_UNUSED,
                              GDestroyNotify child_setup_data_destroy, int timeout G_GNUC_UNUSED,
                              GCancellable *cancellable G_GNUC_UNUSED, VteTerminalSpawnAsyncCallback callback,
                              gpointer user_data)
{
  GError *error = NULL;
  GSubprocessLauncher *launcher = g_subprocess_launcher_new(
      G_SUBPROCESS_FLAGS_STDIN_PIPE | G_SUBPROCESS_FLAGS_STDOUT_PIPE | G_SUBPROCESS_FLAGS_STDERR_MERGE);
  GPtrArray *args = g_ptr_array_new_with_free_func(g_free);
  char *name = g_path_get_basename(argv[0]);

  g_ptr_array_add(args, program_path(argv[0]));
  for (int i = 1; argv[i]; i++)
    g_ptr_array_add(args, g_strdup(argv[i]));
  if (!argv[1] && (g_ascii_strcasecmp(name, "cmd.exe") == 0 || g_ascii_strcasecmp(name, "cmd") == 0)) {
    /* UTF-8 both ways, like everything else t-code reads; cmd echoes the lines it is sent */
    g_ptr_array_add(args, g_strdup("/K"));
    g_ptr_array_add(args, g_strdup("chcp 65001>nul"));
  }
  g_ptr_array_add(args, NULL);
  if (working_directory)
    g_subprocess_launcher_set_cwd(launcher, working_directory);
  if (envv)
    g_subprocess_launcher_set_environ(launcher, envv);

  GSubprocess *proc = g_subprocess_launcher_spawnv(launcher, (const char *const *)args->pdata, &error);
  if (proc) {
    g_clear_object(&term->proc);
    g_clear_object(&term->in);
    term->proc = proc;
    term->in = g_object_ref(g_subprocess_get_stdin_pipe(proc));
    read_more(term);
    g_subprocess_wait_async(proc, NULL, wait_done, g_object_ref(term));
  }
  if (callback)
    callback(term, proc ? (GPid)(intptr_t)atoi(g_subprocess_get_identifier(proc)) : 0, error, user_data);
  g_clear_error(&error);
  if (child_setup_data_destroy && child_setup_data)
    child_setup_data_destroy(child_setup_data);
  g_free(name);
  g_ptr_array_unref(args);
  g_object_unref(launcher);
}

/* Links ------------------------------------------------------------------------------------------ */

VteRegex *vte_regex_new_for_match(const char *pattern, gssize pattern_length, guint32 flags G_GNUC_UNUSED,
                                  GError **error)
{
  char *p = g_strndup(pattern, pattern_length < 0 ? strlen(pattern) : (gsize)pattern_length);
  GRegex *regex = g_regex_new(p, G_REGEX_MULTILINE | G_REGEX_OPTIMIZE, 0, error);

  g_free(p);
  if (!regex)
    return NULL;
  VteRegex *r = g_new0(VteRegex, 1);
  r->regex = regex;
  r->refs = 1;
  return r;
}

void vte_regex_unref(VteRegex *regex)
{
  if (regex && --regex->refs == 0) {
    g_regex_unref(regex->regex);
    g_free(regex);
  }
}

int vte_terminal_match_add_regex(VteTerminal *term, VteRegex *regex, guint32 flags G_GNUC_UNUSED)
{
  regex->refs++;
  g_ptr_array_add(term->regexes, regex);
  return (int)term->regexes->len - 1;
}

void vte_terminal_match_set_cursor_name(VteTerminal *term G_GNUC_UNUSED, int tag G_GNUC_UNUSED,
                                        const char *cursor_name G_GNUC_UNUSED)
{
}

/* The text a link pattern matches under (x, y) of the terminal. */
char *vte_terminal_check_match_at(VteTerminal *term, double x, double y, int *tag)
{
  graphene_point_t in = GRAPHENE_POINT_INIT((float)x, (float)y), out;
  if (!gtk_widget_compute_point(GTK_WIDGET(term), GTK_WIDGET(term->view), &in, &out))
    return NULL;
  int bx, by;
  gtk_text_view_window_to_buffer_coords(term->view, GTK_TEXT_WINDOW_WIDGET, (int)out.x, (int)out.y, &bx, &by);
  GtkTextIter at, start, end;
  if (!gtk_text_view_get_iter_at_location(term->view, &at, bx, by))
    return NULL;
  start = at;
  gtk_text_iter_set_line_offset(&start, 0);
  end = start;
  if (!gtk_text_iter_ends_line(&end))
    gtk_text_iter_forward_to_line_end(&end);
  char *line = gtk_text_iter_get_text(&start, &end);
  char *prefix = gtk_text_iter_get_text(&start, &at);
  gsize offset = strlen(prefix);
  char *found = NULL;

  for (guint i = 0; !found && i < term->regexes->len; i++) {
    VteRegex *r = term->regexes->pdata[i];
    GMatchInfo *info = NULL;
    g_regex_match(r->regex, line, 0, &info);
    while (!found && g_match_info_matches(info)) {
      int s, e;
      if (g_match_info_fetch_pos(info, 0, &s, &e) && (gsize)s <= offset && offset < (gsize)e) {
        found = g_match_info_fetch(info, 0);
        if (tag)
          *tag = (int)i;
      }
      g_match_info_next(info, NULL);
    }
    g_match_info_free(info);
  }
  g_free(prefix);
  g_free(line);
  return found;
}

GUri *vte_terminal_ref_termprop_uri(VteTerminal *term G_GNUC_UNUSED, const char *prop G_GNUC_UNUSED)
{
  return NULL;
}

void vte_terminal_get_cursor_position(VteTerminal *term, glong *column, glong *row)
{
  GtkTextIter end, start;

  gtk_text_buffer_get_end_iter(term->buffer, &end);
  start = end;
  gtk_text_iter_set_line_offset(&start, 0);
  if (column)
    *column = gtk_text_iter_get_line_offset(&end);
  if (row)
    *row = gtk_text_iter_get_line(&end);
}

/* No pseudo terminals ---------------------------------------------------------------------------- */

VtePty *vte_pty_new_sync(VtePtyFlags flags G_GNUC_UNUSED, GCancellable *cancellable G_GNUC_UNUSED, GError **error)
{
  g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED, "No pseudo terminal on Windows yet");
  return NULL;
}

int vte_pty_get_fd(VtePty *pty G_GNUC_UNUSED)
{
  return -1;
}

VtePty *vte_terminal_get_pty(VteTerminal *term G_GNUC_UNUSED)
{
  return NULL;
}

void vte_terminal_set_pty(VteTerminal *term G_GNUC_UNUSED, VtePty *pty G_GNUC_UNUSED)
{
}

/* cmd.exe: it is on every Windows, and its prompt shows over pipes (PowerShell's does not). */
char *vte_get_user_shell(void)
{
  const char *comspec = g_getenv("COMSPEC");
  return g_strdup(comspec && *comspec ? comspec : "cmd.exe");
}

guint vte_get_major_version(void)
{
  return 0;
}
guint vte_get_minor_version(void)
{
  return 0;
}
guint vte_get_micro_version(void)
{
  return 0;
}

/* The widget ------------------------------------------------------------------------------------- */

static gboolean vte_grab_focus(GtkWidget *widget)
{
  return gtk_widget_grab_focus(GTK_WIDGET(VTE_TERMINAL(widget)->view));
}

static void vte_dispose(GObject *object)
{
  VteTerminal *term = VTE_TERMINAL(object);

  if (term->cancel)
    g_cancellable_cancel(term->cancel);
  if (term->proc)
    win32_kill_tree(atoi(g_subprocess_get_identifier(term->proc)));
  g_clear_object(&term->in);
  g_clear_object(&term->proc);
  g_clear_object(&term->cancel);
  g_clear_pointer(&term->scroll, gtk_widget_unparent);
  if (term->css) {
    gtk_style_context_remove_provider_for_display(gdk_display_get_default(), GTK_STYLE_PROVIDER(term->css));
    g_clear_object(&term->css);
  }
  G_OBJECT_CLASS(vte_terminal_parent_class)->dispose(object);
}

static void vte_finalize(GObject *object)
{
  VteTerminal *term = VTE_TERMINAL(object);

  if (term->font)
    pango_font_description_free(term->font);
  g_free(term->css_class);
  g_string_free(term->line, TRUE);
  g_byte_array_unref(term->rest);
  g_ptr_array_unref(term->regexes);
  G_OBJECT_CLASS(vte_terminal_parent_class)->finalize(object);
}

static void vte_terminal_class_init(VteTerminalClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS(klass);
  GtkWidgetClass *widget_class = GTK_WIDGET_CLASS(klass);

  object_class->dispose = vte_dispose;
  object_class->finalize = vte_finalize;
  widget_class->grab_focus = vte_grab_focus;
  gtk_widget_class_set_layout_manager_type(widget_class, GTK_TYPE_BIN_LAYOUT);
  signals[CHILD_EXITED] = g_signal_new("child-exited", G_TYPE_FROM_CLASS(klass), G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL,
                                       G_TYPE_NONE, 1, G_TYPE_INT);
}

static void vte_terminal_init(VteTerminal *term)
{
  static int count;

  term->line = g_string_new(NULL);
  term->rest = g_byte_array_new();
  term->regexes = g_ptr_array_new_with_free_func((GDestroyNotify)vte_regex_unref);
  term->cancel = g_cancellable_new();
  term->scale = 1.0;
  term->fg = (GdkRGBA){ 0.85, 0.85, 0.85, 1 };
  term->bg = (GdkRGBA){ 0.1, 0.1, 0.1, 1 };
  term->css_class = g_strdup_printf("tcode-vte-%d", ++count);
  term->css = gtk_css_provider_new();
  gtk_style_context_add_provider_for_display(gdk_display_get_default(), GTK_STYLE_PROVIDER(term->css),
                                             GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);

  term->view = GTK_TEXT_VIEW(gtk_text_view_new());
  term->buffer = gtk_text_view_get_buffer(term->view);
  gtk_text_view_set_editable(term->view, FALSE);
  gtk_text_view_set_cursor_visible(term->view, TRUE);
  gtk_text_view_set_monospace(term->view, TRUE);
  gtk_text_view_set_wrap_mode(term->view, GTK_WRAP_CHAR);
  gtk_text_view_set_left_margin(term->view, 4);
  gtk_widget_add_css_class(GTK_WIDGET(term->view), term->css_class);
  gtk_widget_add_css_class(GTK_WIDGET(term), term->css_class);

  GtkEventController *key = gtk_event_controller_key_new();
  gtk_event_controller_set_propagation_phase(key, GTK_PHASE_CAPTURE);
  g_signal_connect(key, "key-pressed", G_CALLBACK(on_key), term);
  gtk_widget_add_controller(GTK_WIDGET(term->view), key);

  term->scroll = gtk_scrolled_window_new();
  gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(term->scroll), GTK_WIDGET(term->view));
  gtk_widget_set_parent(term->scroll, GTK_WIDGET(term));
  gtk_widget_set_focusable(GTK_WIDGET(term), TRUE);
  update_css(term);
}

GtkWidget *vte_terminal_new(void)
{
  return g_object_new(VTE_TYPE_TERMINAL, NULL);
}

#endif /* G_OS_WIN32 */

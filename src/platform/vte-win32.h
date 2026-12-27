/*
 * The part of VTE's API t-code uses, for Windows, where there is no VTE. VteTerminal draws libvterm's
 * screen and runs its program in a pseudo console (ConPTY), so editors and pagers work in it. There
 * is no pseudo terminal device to hand to another program (the VtePty calls). Only built on Windows:
 * app.h includes <vte/vte.h> elsewhere.
 */
#pragma once

#include <gtk/gtk.h>

G_BEGIN_DECLS

#define VTE_TYPE_TERMINAL (vte_terminal_get_type())
G_DECLARE_FINAL_TYPE(VteTerminal, vte_terminal, VTE, TERMINAL, GtkWidget)

typedef struct _VtePty VtePty;
typedef struct _VteRegex VteRegex;

typedef enum { VTE_PTY_DEFAULT = 0 } VtePtyFlags;
typedef enum { VTE_FORMAT_TEXT = 1, VTE_FORMAT_HTML = 2 } VteFormat;

#define VTE_TERMPROP_CURRENT_DIRECTORY_URI "vte.cwd"

/* pid is the program's process id (not a handle), as an integer in a GPid. */
typedef void (*VteTerminalSpawnAsyncCallback)(VteTerminal *terminal, GPid pid, GError *error, gpointer user_data);

GtkWidget *vte_terminal_new(void);
void vte_terminal_spawn_async(VteTerminal *terminal, VtePtyFlags pty_flags, const char *working_directory, char **argv,
                              char **envv, GSpawnFlags spawn_flags, GSpawnChildSetupFunc child_setup,
                              gpointer child_setup_data, GDestroyNotify child_setup_data_destroy, int timeout,
                              GCancellable *cancellable, VteTerminalSpawnAsyncCallback callback, gpointer user_data);
void vte_terminal_feed(VteTerminal *terminal, const char *data, gssize length);
void vte_terminal_feed_child(VteTerminal *terminal, const char *text, gssize length);
void vte_terminal_reset(VteTerminal *terminal, gboolean clear_tabstops, gboolean clear_history);

void vte_terminal_set_font(VteTerminal *terminal, const PangoFontDescription *font_desc);
void vte_terminal_set_font_scale(VteTerminal *terminal, double scale);
glong vte_terminal_get_column_count(VteTerminal *terminal);
void vte_terminal_set_colors(VteTerminal *terminal, const GdkRGBA *foreground, const GdkRGBA *background,
                             const GdkRGBA *palette, gsize palette_size);
void vte_terminal_set_scrollback_lines(VteTerminal *terminal, glong lines);
void vte_terminal_set_mouse_autohide(VteTerminal *terminal, gboolean setting);
void vte_terminal_set_clear_background(VteTerminal *terminal, gboolean setting);
void vte_terminal_set_context_menu_model(VteTerminal *terminal, GMenuModel *model);

void vte_terminal_copy_clipboard_format(VteTerminal *terminal, VteFormat format);
char *vte_terminal_get_text_format(VteTerminal *terminal, VteFormat format);
const PangoFontDescription *vte_terminal_get_font(VteTerminal *terminal);
void vte_terminal_paste_clipboard(VteTerminal *terminal);
void vte_terminal_select_all(VteTerminal *terminal);
void vte_terminal_get_cursor_position(VteTerminal *terminal, glong *column, glong *row);

VteRegex *vte_regex_new_for_match(const char *pattern, gssize pattern_length, guint32 flags, GError **error);
void vte_regex_unref(VteRegex *regex);
int vte_terminal_match_add_regex(VteTerminal *terminal, VteRegex *regex, guint32 flags);
void vte_terminal_match_set_cursor_name(VteTerminal *terminal, int tag, const char *cursor_name);
char *vte_terminal_check_match_at(VteTerminal *terminal, double x, double y, int *tag);
GUri *vte_terminal_ref_termprop_uri(VteTerminal *terminal, const char *prop);

/* No pseudo terminal devices on Windows: vte_pty_new_sync fails, the others do nothing. */
VtePty *vte_pty_new_sync(VtePtyFlags flags, GCancellable *cancellable, GError **error);
int vte_pty_get_fd(VtePty *pty);
VtePty *vte_terminal_get_pty(VteTerminal *terminal);
void vte_terminal_set_pty(VteTerminal *terminal, VtePty *pty);

char *vte_get_user_shell(void);
guint vte_get_major_version(void);
guint vte_get_minor_version(void);
guint vte_get_micro_version(void);

G_END_DECLS

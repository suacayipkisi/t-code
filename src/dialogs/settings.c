/*
 * The Settings window (Ctrl+, or the gear in the title bar): pages listed on the left (General,
 * Editor, Indentation, Appearance, C / C++, Language Servers, Keyboard Shortcuts, Edit by Hand). Every change applies at once, to the open
 * editors too, and is saved in settings.ini, which can also be edited by hand.
 */
#include "dialogs/settings.h"

#include "application/i18n.h"
#include "dialogs/keybinds.h"
#include "editor/editor.h"
#include "editor/editorview.h"
#include "editor/preview/preview.h"
#include "editor/tabs.h"
#include "lsp/client/client.h"
#include "lsp/servers.h"
#include "project/session.h"
#include "project/trust.h"
#include "project/userfiles.h"
#include "window/terminal.h"
#include "window/theme.h"
#include "window/window.h"
#include "window/palette.h"
#include "plugins/plugins.h"

#include <string.h>

static const char *const css =
    ".tcode-settings { background: var(--tc-panel); }"
    ".tcode-settings .section { font-weight: bold; font-size: 1.2em; color: var(--tc-fg-bright); margin: 16px 0 8px; }"
    ".tcode-settings stacksidebar { min-width: 150px; border-right: 1px solid var(--tc-border); }"
    ".tcode-settings stacksidebar list { background: var(--tc-frame); }"
    ".tcode-settings stacksidebar row { padding: 4px 12px; }"
    ".tcode-settings .name { color: var(--tc-fg); }"
    ".tcode-settings .note { color: var(--tc-fg-dim); font-size: 0.85em; }";

static GtkWidget *window; /* the Settings window while it is open */
static char *last_page;   /* the page shown when it closed: it opens there again */

/* Applies the settings again to every open editor. */
static void each_editor(App *t)
{
  int n = tab_count(t);

  for (int i = 0; i < n; i++)
    if (tab_nth(t, i)->kind == TAB_EDITOR)
      editor_view_apply_settings(tab_nth(t, i));
}

/* The App, from any widget in the Settings window (show_settings hangs it on the window). */
static App *app_of(GtkWidget *widget)
{
  return g_object_get_data(G_OBJECT(gtk_widget_get_root(widget)), "t-code-app");
}

/* A switch or number field for a setting changed: the setting takes its value, apply (when not
 * NULL) puts it into effect, and the settings are saved. */
static void setting_changed(GtkWidget *control, App *t)
{
  void (*apply)(App *t) = g_object_get_data(G_OBJECT(control), "t-code-apply");

  if (apply)
    apply(t);
  session_save_settings(t);
}

static void on_setting_switch(GtkSwitch *toggle, GParamSpec *spec G_GNUC_UNUSED, gboolean *setting)
{
  *setting = gtk_switch_get_active(toggle);
  setting_changed(GTK_WIDGET(toggle), app_of(GTK_WIDGET(toggle)));
}

static void on_setting_spin(GtkSpinButton *spin, int *setting)
{
  *setting = gtk_spin_button_get_value_as_int(spin);
  setting_changed(GTK_WIDGET(spin), app_of(GTK_WIDGET(spin)));
}

/* A switch showing *setting, which sets it when flipped (then apply; see setting_changed). */
static GtkWidget *setting_switch(gboolean *setting, void (*apply)(App *t))
{
  GtkWidget *toggle = gtk_switch_new();

  gtk_switch_set_active(GTK_SWITCH(toggle), *setting);
  g_object_set_data(G_OBJECT(toggle), "t-code-apply", apply);
  g_signal_connect(toggle, "notify::active", G_CALLBACK(on_setting_switch), setting);
  return toggle;
}

/* A number field from low to high showing *setting, which sets it when it changes (then apply). */
static GtkWidget *setting_spin(int *setting, int low, int high, void (*apply)(App *t))
{
  GtkWidget *spin = gtk_spin_button_new_with_range(low, high, 1);

  gtk_spin_button_set_value(GTK_SPIN_BUTTON(spin), *setting);
  g_object_set_data(G_OBJECT(spin), "t-code-apply", apply);
  g_signal_connect(spin, "value-changed", G_CALLBACK(on_setting_spin), setting);
  return spin;
}

static void on_coloring(GtkSwitch *toggle, GParamSpec *spec G_GNUC_UNUSED, gpointer data G_GNUC_UNUSED)
{
  App *t = app_of(GTK_WIDGET(toggle));

  if (gtk_switch_get_active(toggle) == t->settings.plain)
    toggle_syntax(t); /* saves the settings */
}

static void on_theme(GtkDropDown *choice, GParamSpec *spec G_GNUC_UNUSED, gpointer data G_GNUC_UNUSED)
{
  App *t = app_of(GTK_WIDGET(choice));

  t->settings.square = gtk_drop_down_get_selected(choice) == 1;
  apply_theme(t);
  session_save_settings(t);
}

static void on_color_theme(GtkDropDown *choice, GParamSpec *spec G_GNUC_UNUSED, gpointer data G_GNUC_UNUSED)
{
  App *t = app_of(GTK_WIDGET(choice));

  g_set_str(&t->settings.color_theme, palette_nth_id((int)gtk_drop_down_get_selected(choice)));
  color_theme_apply(t, t->settings.color_theme);
  session_save_settings(t);
}

/* A drop-down of the color themes, the current one chosen. */
static GtkWidget *color_themes(void)
{
  const char **names = g_new0(const char *, palette_count() + 1);
  GtkWidget *choice;
  int current = 0;

  for (int i = 0; i < palette_count(); i++) {
    names[i] = palette_nth_name(i);
    if (g_strcmp0(palette_nth_id(i), palette_id()) == 0)
      current = i;
  }
  choice = gtk_drop_down_new_from_strings(names);
  gtk_drop_down_set_selected(GTK_DROP_DOWN(choice), current);
  g_signal_connect(choice, "notify::selected", G_CALLBACK(on_color_theme), NULL);
  g_free(names);
  return choice;
}

/* The "Open" buttons: data opens a file to edit by hand, in an editor tab over this window. */
static void on_open_file(GtkButton *button, gpointer data)
{
  App *t = app_of(GTK_WIDGET(button));
  void (*open)(App *t) = data;

  gtk_window_close(GTK_WINDOW(window));
  open(t);
}

static GtkWidget *open_button(void (*open)(App *t))
{
  GtkWidget *button = gtk_button_new_with_label(_("Open"));

  g_signal_connect(button, "clicked", G_CALLBACK(on_open_file), open);
  return button;
}

static void on_text_size(GtkSpinButton *spin, gpointer data G_GNUC_UNUSED)
{
  App *t = app_of(GTK_WIDGET(spin));

  set_font_scale(t, gtk_spin_button_get_value(spin) / 100);
  session_save_settings(t); /* kept even if t-code does not close normally */
}

static void on_preview_size(GtkSpinButton *spin, gpointer data G_GNUC_UNUSED)
{
  App *t = app_of(GTK_WIDGET(spin));

  set_preview_zoom_scale(t, gtk_spin_button_get_value(spin) / 100);
  session_save_settings(t);
}

static void on_html_preview_size(GtkSpinButton *spin, gpointer data G_GNUC_UNUSED)
{
  App *t = app_of(GTK_WIDGET(spin));

  set_html_preview_zoom_scale(t, gtk_spin_button_get_value(spin) / 100);
  session_save_settings(t);
}

/* Font buttons: data is the setting (&t->settings.font or files_font) they change. */
static void on_font(GtkFontDialogButton *button, GParamSpec *spec G_GNUC_UNUSED, gpointer data)
{
  App *t = app_of(GTK_WIDGET(button));
  PangoFontDescription *desc = gtk_font_dialog_button_get_font_desc(button);
  char **setting = data;

  if (!desc)
    return;
  g_free(*setting);
  *setting = pango_font_description_to_string(desc);
  apply_fonts(t);
  session_save_settings(t);
}

/* The font dialog's filter: fixed width font families (and their faces) only. */
static gboolean is_monospace(gpointer item, gpointer data G_GNUC_UNUSED)
{
  PangoFontFamily *family = PANGO_IS_FONT_FACE(item) ? pango_font_face_get_family(item) : item;

  return PANGO_IS_FONT_FAMILY(family) && pango_font_family_is_monospace(family);
}

/* A font button for a font setting. monospace: only fixed width fonts are listed (code is aligned by
 * columns, and a terminal puts every character in a cell of the same width); else every font (file names
 * need no columns, though a fixed width one is still there to pick). */
static GtkWidget *font_for(char **setting, gboolean monospace)
{
  GtkFontDialog *dialog = gtk_font_dialog_new();
  GtkWidget *button = gtk_font_dialog_button_new(dialog); /* takes the dialog */
  PangoFontDescription *desc = pango_font_description_from_string(*setting);

  gtk_font_dialog_set_title(dialog, _("Font"));
  if (monospace) {
    GtkCustomFilter *filter = gtk_custom_filter_new(is_monospace, NULL, NULL);
    gtk_font_dialog_set_filter(dialog, GTK_FILTER(filter));
    g_object_unref(filter);
  }
  gtk_font_dialog_button_set_font_desc(GTK_FONT_DIALOG_BUTTON(button), desc);
  pango_font_description_free(desc);
  g_signal_connect(button, "notify::font-desc", G_CALLBACK(on_font), setting);
  return button;
}

/* The font GTK uses now where nothing sets one: the interface font setting's, else the system's; without the
 * families after the first, which only fill in symbols. */
static PangoFontDescription *interface_font_now(void)
{
  char *name = NULL;

  g_object_get(gtk_settings_get_default(), "gtk-font-name", &name, NULL);
  PangoFontDescription *desc = pango_font_description_from_string(name ? name : "Sans 11");
  g_free(name);
  const char *families = pango_font_description_get_family(desc), *comma = families ? strchr(families, ',') : NULL;
  if (comma) {
    char *first = g_strndup(families, (gsize)(comma - families));
    pango_font_description_set_family(desc, first);
    g_free(first);
  }
  return desc;
}

/* The interface font row's buttons: "Default" when another font than t-code's is set, "System" unless the
 * desktop's is */
static void sync_interface_buttons(App *t, GtkWidget *row)
{
  GtkWidget *button = gtk_widget_get_first_child(row), *standard = gtk_widget_get_next_sibling(button);
  GtkWidget *system = gtk_widget_get_next_sibling(standard);
  gboolean is_system = g_strcmp0(t->settings.ui_font, UI_FONT_SYSTEM) == 0;

  gtk_widget_set_sensitive(standard, t->settings.ui_font != NULL);
  gtk_widget_set_sensitive(system, !is_system);
}

static void on_interface_font(GtkFontDialogButton *button, GParamSpec *spec G_GNUC_UNUSED, gpointer data G_GNUC_UNUSED)
{
  App *t = app_of(GTK_WIDGET(button));
  PangoFontDescription *desc = gtk_font_dialog_button_get_font_desc(button);

  if (!desc)
    return;
  g_free(t->settings.ui_font);
  t->settings.ui_font = pango_font_description_to_string(desc);
  apply_interface_font(t);
  sync_interface_buttons(t, gtk_widget_get_parent(GTK_WIDGET(button)));
  session_save_settings(t);
}

/* "Default" (t-code's own, Inter: no value) or "System" (the desktop's); the font button shows it. */
static void on_interface_font_reset(GtkButton *clicked, gpointer data)
{
  App *t = app_of(GTK_WIDGET(clicked));
  GtkWidget *row = gtk_widget_get_parent(GTK_WIDGET(clicked));
  GtkFontDialogButton *button = GTK_FONT_DIALOG_BUTTON(gtk_widget_get_first_child(row));

  g_set_str(&t->settings.ui_font, data);
  apply_interface_font(t);
  PangoFontDescription *desc = interface_font_now();
  g_signal_handlers_block_by_func(button, on_interface_font, NULL);
  gtk_font_dialog_button_set_font_desc(button, desc);
  g_signal_handlers_unblock_by_func(button, on_interface_font, NULL);
  pango_font_description_free(desc);
  sync_interface_buttons(t, row);
  session_save_settings(t);
}

/* The interface font: a font button (any font), "Default", which goes back to t-code's own (Inter), and
 * "System", the desktop's. */
static GtkWidget *interface_font_row(App *t)
{
  GtkFontDialog *dialog = gtk_font_dialog_new();
  GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6), *button = gtk_font_dialog_button_new(dialog);
  GtkWidget *standard = gtk_button_new_with_label(_("Default"));
  GtkWidget *system = gtk_button_new_with_label(_("System"));
  PangoFontDescription *desc = interface_font_now();

  gtk_font_dialog_set_title(dialog, _("Font"));
  gtk_font_dialog_button_set_font_desc(GTK_FONT_DIALOG_BUTTON(button), desc);
  pango_font_description_free(desc);
  gtk_widget_set_tooltip_text(standard, _("t-code's interface font, Inter"));
  gtk_widget_set_tooltip_text(system, _("The desktop's interface font"));
  g_signal_connect(button, "notify::font-desc", G_CALLBACK(on_interface_font), NULL);
  g_signal_connect(standard, "clicked", G_CALLBACK(on_interface_font_reset), NULL);
  g_signal_connect(system, "clicked", G_CALLBACK(on_interface_font_reset), (gpointer)UI_FONT_SYSTEM);
  gtk_box_append(GTK_BOX(box), button);
  gtk_box_append(GTK_BOX(box), standard);
  gtk_box_append(GTK_BOX(box), system);
  sync_interface_buttons(t, box);
  return box;
}

/* The language: System, English (the default), then each translation next to t-code (by its own name). The
 * codes are on the drop-down as "t-code-codes", in the same order. */
static void on_language(GtkDropDown *choice, GParamSpec *spec G_GNUC_UNUSED, gpointer data)
{
  App *t = app_of(GTK_WIDGET(choice));
  const char *const *codes = g_object_get_data(G_OBJECT(choice), "t-code-codes");
  guint i = gtk_drop_down_get_selected(choice);

  g_set_str(&t->settings.language, i == 1 ? NULL : codes[i]); /* English is the default: no value */
  gtk_widget_set_visible(GTK_WIDGET(data), TRUE);             /* "takes effect at the next start" */
  session_save_settings(t);
}

static GtkWidget *language_row(App *t, GtkWidget *note)
{
  GStrv found = i18n_languages();
  GStrvBuilder *names = g_strv_builder_new(), *codes = g_strv_builder_new();
  guint selected = 0, n = 2;

  g_strv_builder_add(names, _("System"));
  g_strv_builder_add(codes, "system");
  g_strv_builder_add(names, "English");
  g_strv_builder_add(codes, "en");
  if (!t->settings.language || strcmp(t->settings.language, "en") == 0)
    selected = 1;
  for (int i = 0; found[i]; i++, n++) {
    g_strv_builder_add(names, i18n_language_name(found[i]));
    g_strv_builder_add(codes, found[i]);
    if (g_strcmp0(t->settings.language, found[i]) == 0)
      selected = n;
  }
  GStrv name_list = g_strv_builder_end(names), code_list = g_strv_builder_end(codes);
  GtkWidget *choice = gtk_drop_down_new_from_strings((const char *const *)name_list);
  gtk_drop_down_set_selected(GTK_DROP_DOWN(choice), selected);
  g_object_set_data_full(G_OBJECT(choice), "t-code-codes", code_list, (GDestroyNotify)g_strfreev);
  g_signal_connect(choice, "notify::selected", G_CALLBACK(on_language), note);
  g_strfreev(name_list);
  g_strfreev(found);
  g_strv_builder_unref(names);
  g_strv_builder_unref(codes);
  return choice;
}

static void on_setting_choice(GtkDropDown *choice, GParamSpec *spec G_GNUC_UNUSED, int *setting)
{
  *setting = (int)gtk_drop_down_get_selected(choice);
  setting_changed(GTK_WIDGET(choice), app_of(GTK_WIDGET(choice)));
}

/* A drop-down of names showing *setting (their index), which sets it when another is picked (then apply). */
static GtkWidget *setting_choice(int *setting, const char *const *names, void (*apply)(App *t))
{
  GtkWidget *choice = gtk_drop_down_new_from_strings(names);

  gtk_drop_down_set_selected(GTK_DROP_DOWN(choice), (guint)*setting);
  g_object_set_data(G_OBJECT(choice), "t-code-apply", apply);
  g_signal_connect(choice, "notify::selected", G_CALLBACK(on_setting_choice), setting);
  return choice;
}

static void on_density(GtkDropDown *choice, GParamSpec *spec G_GNUC_UNUSED, gpointer data G_GNUC_UNUSED)
{
  App *t = app_of(GTK_WIDGET(choice));

  t->settings.compact = gtk_drop_down_get_selected(choice) == 0;
  apply_theme(t);
  each_editor(t); /* the gutter's columns */
  session_save_settings(t);
}

static gboolean setting_divider_color; /* the reset is setting the button: not the user's pick */

static void on_divider_color(GtkColorDialogButton *button, GParamSpec *spec G_GNUC_UNUSED, gpointer data G_GNUC_UNUSED)
{
  App *t = app_of(GTK_WIDGET(button));

  if (setting_divider_color)
    return;
  char *color = gdk_rgba_to_string(gtk_color_dialog_button_get_rgba(button));
  set_divider_color(t, palette_id(), color); /* this color theme's */
  g_free(color);
  apply_theme(t);
  session_save_settings(t);
}

/* The divider color goes back to the color theme's border. */
static void on_divider_color_reset(GtkButton *reset, GtkColorDialogButton *button)
{
  App *t = app_of(GTK_WIDGET(reset));

  set_divider_color(t, palette_id(), NULL);
  setting_divider_color = TRUE;
  gtk_color_dialog_button_set_rgba(button, palette_rgba(PAL_DIVIDER));
  setting_divider_color = FALSE;
  apply_theme(t);
  session_save_settings(t);
}

/* The divider color's button and its "Theme" reset. */
static GtkWidget *divider_color(App *t)
{
  GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
  GtkWidget *button = gtk_color_dialog_button_new(gtk_color_dialog_new()); /* takes the dialog */
  GtkWidget *reset = gtk_button_new_with_label(_("Theme"));
  GdkRGBA color = *palette_rgba(PAL_DIVIDER);

  if (divider_color_for(t, palette_id()))
    gdk_rgba_parse(&color,
                   divider_color_for(t, palette_id())); /* not a color GDK reads (var(...)): the theme's shows */
  gtk_color_dialog_button_set_rgba(GTK_COLOR_DIALOG_BUTTON(button), &color);
  g_signal_connect(button, "notify::rgba", G_CALLBACK(on_divider_color), NULL);
  gtk_widget_set_tooltip_text(reset, _("The color theme's own divider color"));
  g_signal_connect(reset, "clicked", G_CALLBACK(on_divider_color_reset), button);
  gtk_box_append(GTK_BOX(box), button);
  gtk_box_append(GTK_BOX(box), reset);
  return box;
}

/* A page's heading, across both columns. */
static void add_heading(GtkGrid *grid, int *row, const char *title)
{
  GtkWidget *heading = gtk_label_new(title);

  gtk_widget_add_css_class(heading, "section");
  gtk_label_set_xalign(GTK_LABEL(heading), 0);
  gtk_grid_attach(grid, heading, 0, (*row)++, 2, 1);
}

/* A row: the name (with a note under it when given) and the control on the right. */
static void add_row(GtkGrid *grid, int *row, const char *name, const char *note, GtkWidget *control)
{
  GtkWidget *labels = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
  GtkWidget *label = gtk_label_new(name);

  gtk_widget_add_css_class(label, "name");
  gtk_label_set_xalign(GTK_LABEL(label), 0);
  gtk_box_append(GTK_BOX(labels), label);
  if (note) {
    GtkWidget *small = gtk_label_new(note);
    gtk_widget_add_css_class(small, "note");
    gtk_label_set_xalign(GTK_LABEL(small), 0);
    gtk_label_set_wrap(GTK_LABEL(small), TRUE);
    gtk_box_append(GTK_BOX(labels), small);
  }
  gtk_widget_set_hexpand(labels, TRUE);
  gtk_widget_set_valign(control, GTK_ALIGN_CENTER);
  gtk_widget_set_halign(control, GTK_ALIGN_END);
  gtk_grid_attach(grid, labels, 0, *row, 1, 1);
  gtk_grid_attach(grid, control, 1, (*row)++, 1, 1);
}

/* A switch, set to on, that calls changed when it is flipped. */
static GtkWidget *switch_for(gboolean on, GCallback changed)
{
  GtkWidget *toggle = gtk_switch_new();

  gtk_switch_set_active(GTK_SWITCH(toggle), on);
  g_signal_connect(toggle, "notify::active", changed, NULL);
  return toggle;
}

/* A number field from low to high, set to value, that calls changed when it changes. */
static GtkWidget *spin_for(double low, double high, double step, double value, GCallback changed)
{
  GtkWidget *spin = gtk_spin_button_new_with_range(low, high, step);

  gtk_spin_button_set_value(GTK_SPIN_BUTTON(spin), value);
  g_signal_connect(spin, "value-changed", changed, NULL);
  return spin;
}

void settings_changed(App *t, gboolean restart_lsp)
{
  if (window) { /* its switches show the old values; forgotten now, so it can open again at once */
    GtkWidget *old = window;
    g_object_remove_weak_pointer(G_OBJECT(old), (gpointer *)&window);
    window = NULL;
    gtk_window_destroy(GTK_WINDOW(old));
  }
  each_editor(t);
  apply_fonts(t);
  editor_view_set_selection(t);
  apply_theme(t);
  if (g_strcmp0(palette_id(), t->settings.color_theme) != 0)
    color_theme_apply(t, t->settings.color_theme);
  if (restart_lsp)
    lsp_restart_clangd(t);
  lsp_reattach(t); /* a built-in server turned on or off */
  lsp_idle_changed(t);
  session_follow_minimal(t);
  apply_interface(t);
}

void settings_set_minimal(App *t, gboolean on)
{
  if (t->settings.minimal == on)
    return;
  session_set_minimal(t, on);
  settings_changed(t, FALSE);
}

/* A panel's switch on the Interface page. */
static void on_panel_switch(GtkSwitch *toggle, GParamSpec *spec G_GNUC_UNUSED, gpointer data)
{
  set_panel_enabled(app_of(GTK_WIDGET(toggle)), panel_names[GPOINTER_TO_INT(data)], gtk_switch_get_active(toggle));
}

/* A built-in language server's switch: off, its editors move to a plugin's server or to none. */
static void on_server_switch(GtkSwitch *toggle, GParamSpec *spec G_GNUC_UNUSED, gpointer data)
{
  App *t = app_of(GTK_WIDGET(toggle));
  guint bit = 1u << GPOINTER_TO_UINT(data);

  t->settings.servers_off =
      gtk_switch_get_active(toggle) ? t->settings.servers_off & ~bit : t->settings.servers_off | bit;
  lsp_reattach(t);
  session_save_settings(t);
}

/* clangd starts again with a setting a second after its last change (a number field changes at each
 * step). */
static guint clangd_restart_id;

static gboolean restart_clangd_now(gpointer data)
{
  clangd_restart_id = 0;
  lsp_restart_clangd(data);
  return G_SOURCE_REMOVE;
}

static void restart_clangd_later(App *t)
{
  g_clear_handle_id(&clangd_restart_id, g_source_remove);
  clangd_restart_id = g_timeout_add_seconds(1, restart_clangd_now, t);
}

static void on_clangd_extra(GtkEditable *entry, gpointer data G_GNUC_UNUSED)
{
  App *t = app_of(GTK_WIDGET(entry));
  const char *text = gtk_editable_get_text(entry);

  g_free(t->settings.clangd.extra);
  t->settings.clangd.extra = *text ? g_strdup(text) : NULL;
  session_save_settings(t);
  restart_clangd_later(t);
}

static char *page_again; /* the page the window showed before a preset closed it */

static gboolean show_again(gpointer data)
{
  g_free(last_page);
  last_page = g_steal_pointer(&page_again); /* closing it may have shown another page */
  show_settings(data);
  return G_SOURCE_REMOVE;
}

void settings_clangd_preset(App *t, gboolean plain)
{
  session_reset_settings(t, "clangd-");
  if (plain) {
    t->settings.clangd.background_index = TRUE;
    t->settings.clangd.threads = 0;
    t->settings.clangd.pch_on_disk = FALSE;
    t->settings.clangd.preamble_dir = FALSE;
    t->settings.clangd.limit_results = 0;
    t->settings.clangd.malloc_trim = TRUE;
    t->settings.clangd.arenas = 0;
    t->settings.clangd.mmap_threshold_kb = 0;
  }
  g_clear_handle_id(&clangd_restart_id, g_source_remove);
  session_save_settings(t);
  settings_changed(t, TRUE); /* closes the window */
}

/* The window opens again on the same page, with the mode's values. In an idle: the switch is still
 * telling of its change, and applying it closes the window. */
static gboolean change_minimal(gpointer data)
{
  App *t = data;

  g_set_str(&page_again, last_page);
  settings_set_minimal(t, !t->settings.minimal);
  return show_again(t);
}

static void on_minimal(GtkSwitch *toggle, GParamSpec *spec G_GNUC_UNUSED, gpointer data G_GNUC_UNUSED)
{
  App *t = app_of(GTK_WIDGET(toggle));

  gtk_widget_set_sensitive(GTK_WIDGET(toggle), FALSE); /* once: this window goes */
  g_idle_add(change_minimal, t);
}

gboolean settings_clangd_plain(App *t)
{
  return t->settings.clangd.threads == 0 && !t->settings.clangd.pch_on_disk && !t->settings.clangd.preamble_dir &&
         t->settings.clangd.limit_results == 0 && t->settings.clangd.arenas == 0 &&
         t->settings.clangd.mmap_threshold_kb == 0;
}

/* "t-code defaults" (data 0) or "Plain clangd" (1); the window opens again on the same page. */
static void on_clangd_preset(GtkButton *button, gpointer data)
{
  App *t = app_of(GTK_WIDGET(button));

  g_set_str(&page_again, last_page);
  settings_clangd_preset(t, GPOINTER_TO_INT(data));
  g_idle_add(show_again, t);
}

static GtkWidget *preset_buttons(void)
{
  GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
  const char *const labels[] = { _("t-code defaults"), _("Plain clangd") };

  for (int i = 0; i < 2; i++) {
    GtkWidget *button = gtk_button_new_with_label(labels[i]);
    g_signal_connect(button, "clicked", G_CALLBACK(on_clangd_preset), GINT_TO_POINTER(i));
    gtk_box_append(GTK_BOX(box), button);
  }
  return box;
}

/* The window's pages. Each gets its rows (from row on: its heading is there) when it is first shown: all of them
 * at once took a third of a second. */

static void fill_general(App *t, GtkGrid *grid, int row)
{
  GtkWidget *restart_note = gtk_label_new(_("Takes effect at the next start"));
  gtk_widget_add_css_class(restart_note, "note");
  gtk_widget_set_visible(restart_note, FALSE);
  GtkWidget *language = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
  gtk_box_append(GTK_BOX(language), restart_note);
  gtk_box_append(GTK_BOX(language), language_row(t, restart_note));
  add_row(grid, &row, _("Language"), _("The interface's language; System: the desktop's"), language);
  add_row(grid, &row, _("Autosave"), _("Save a second after the last change"),
          setting_switch(&t->settings.autosave, NULL));
  add_row(grid, &row, _("Reopen the last project"),
          _("When started from the app menu (not from a folder in a terminal)"),
          setting_switch(&t->settings.reopen_last, NULL));
  add_row(grid, &row, _("Remember expanded folders"),
          _("The Files panel keeps each project's open folders between runs"),
          setting_switch(&t->settings.remember_expanded, NULL));
  add_row(grid, &row, _("Terminal with files alone"),
          _("Started with files and no folder (t-code main.c, a file manager's Open With): the terminal at the"
            " bottom shows too. The side panels stay hidden; t-code main.c --project opens the folder"),
          setting_switch(&t->settings.files_terminal, NULL));
  add_row(grid, &row, _("Check for updates"),
          _("Once at start-up, the latest release on GitHub goes against t-code; a newer one asks (also"
            " \"Check for Updates Now\")"),
          setting_switch(&t->settings.check_updates, NULL));
  add_row(grid, &row, _("Install updates"),
          _("The update window offers to download the new release, check its signature and install it (an"
            " AppImage, or a release package through pkexec); off: only the release page"),
          setting_switch(&t->settings.install_updates, NULL));
  add_row(grid, &row, _("Trust all folders"),
          _("Run every project's own programs without asking: its venv's Python, its node_modules TypeScript,"
            " Rust build scripts, the test listing. Off: only in folders you trusted"),
          setting_switch(&t->settings.trust_all, trust_changed));
}

static void fill_editor(App *t, GtkGrid *grid, int row)
{
  add_row(grid, &row, _("Minimap"), _("A small picture of the file next to the scrollbar"),
          setting_switch(&t->settings.minimap, each_editor));
  add_row(grid, &row, _("Sticky scroll"),
          _("The first lines of the blocks around the top (namespace, function, loop) stay at the top"),
          setting_switch(&t->settings.sticky_scroll, each_editor));
  add_row(grid, &row, _("Code coloring"), _("Also F7"), switch_for(!t->settings.plain, G_CALLBACK(on_coloring)));
  add_row(grid, &row, _("Indent guides"), _("Lines at each indentation level; the block around the cursor in color"),
          setting_switch(&t->settings.guides, each_editor));
  add_row(grid, &row, _("Indent dots"),
          _("A dot for each space before a line's text, one of each indentation level stronger"),
          setting_switch(&t->settings.indent_dots, each_editor));
  add_row(grid, &row, _("Stronger dot first"), _("With indent dots: on each level's first space; off: on its last"),
          setting_switch(&t->settings.dots_first, each_editor));
  add_row(grid, &row, _("Word wrap"), _("Lines longer than the editor continue on the next row"),
          setting_switch(&t->settings.word_wrap, each_editor));
  add_row(grid, &row, _("Wrap at ruler"),
          _("With word wrap: at the ruler column; an editor narrower than that wraps at its edge"),
          setting_switch(&t->settings.wrap_at_ruler, each_editor));
  add_row(grid, &row, _("Inlay hints"),
          _("Parameter names and deduced types inside the lines, from the language servers"),
          setting_switch(&t->settings.inlay_hints, each_editor));
  add_row(grid, &row, _("Breadcrumbs"), _("The file's folders and the symbols around the cursor, over each editor"),
          setting_switch(&t->settings.breadcrumbs, each_editor));
  add_row(grid, &row, _("Line blame"), _("Who last changed the line you click, and in which commit, after its end"),
          setting_switch(&t->settings.line_blame, each_editor));
  add_row(grid, &row, _("Relative line numbers"),
          _("Numbers count up and down from the cursor's line, which shows its own (also Ctrl+Alt+L)"),
          setting_switch(&t->settings.relative_numbers, each_editor));
  add_row(grid, &row, _("Ruler column"),
          _("A vertical line after this column, to keep lines short. Type 0 to turn it off"),
          setting_spin(&t->settings.ruler, 0, 300, each_editor));
  add_row(grid, &row, _("Editor Autosave (ms)"), _("Set value of the autosave after editing (max 5 min (300'000 ms))"),
          setting_spin(&t->settings.autosave_ms, 0, 300000, each_editor));
}

static void fill_indentation(App *t, GtkGrid *grid, int row)
{
  add_row(grid, &row, _("Tab size"),
          _("For projects without their own: the status bar's choice, .editorconfig or .clang-format come first"),
          setting_spin(&t->settings.tab_size, 1, 16, each_editor));
  add_row(grid, &row, _("Insert spaces for Tab"), NULL, setting_switch(&t->settings.tabs_to_spaces, each_editor));
  add_row(grid, &row, _("Detect indentation"),
          _("Files indented with tabs or another number of spaces keep it (applies to files opened from now on)"),
          setting_switch(&t->settings.detect_indent, NULL));
}

static void fill_appearance(App *t, GtkGrid *grid, int row)
{
  add_row(grid, &row, _("Insane Minimal mode"),
          _("Only the code, the tabs and a short status bar; completion, parameter hints and hovers show at the"
            " bottom right, completion only on Ctrl+Space. What you turn on again in these settings while in the"
            " mode stays in the mode"),
          switch_for(t->settings.minimal, G_CALLBACK(on_minimal)));
  GtkWidget *theme = gtk_drop_down_new_from_strings((const char *const[]){ _("Rounded"), _("Square"), NULL });
  gtk_drop_down_set_selected(GTK_DROP_DOWN(theme), t->settings.square ? 1 : 0);
  g_signal_connect(theme, "notify::selected", G_CALLBACK(on_theme), NULL);
  add_row(grid, &row, _("Color theme"), _("Also \"Preferences: Color Theme\" in the command palette"), color_themes());
  add_row(grid, &row, _("Theme"), _("Rounded panels on a darker frame, or flat ones with lines between"), theme);
  add_row(grid, &row, _("Corner radius"),
          _("The rounded theme's panel corners in pixels; buttons, tabs and menus follow"),
          setting_spin(&t->settings.corner_radius, 0, 24, apply_theme));
  GtkWidget *density = gtk_drop_down_new_from_strings((const char *const[]){ _("Compact"), _("Normal"), NULL });
  gtk_drop_down_set_selected(GTK_DROP_DOWN(density), t->settings.compact ? 0 : 1);
  g_signal_connect(density, "notify::selected", G_CALLBACK(on_density), NULL);
  add_row(grid, &row, _("Density"),
          _("Compact: thinner tabs, panel headers, menus and line number column; Normal: roomier"), density);
  add_row(grid, &row, _("Panel dividers"),
          _("Between the panels: the theme's (rounded: a gap with dots, square: a line), a gap with dots, a gap"
            " or a line"),
          setting_choice(&t->settings.divider,
                         (const char *const[]){ _("Theme's"), _("Gap with dots"), _("Gap"), _("Line"), NULL },
                         apply_theme));
  add_row(grid, &row, _("Divider size (px)"), _("The gap's or the line's width; 0: the theme's (6 px gap, 1 px line)"),
          setting_spin(&t->settings.divider_size, 0, 24, apply_theme));
  add_row(grid, &row, _("Panel outline"),
          _("The rounded theme's panels get a thin edge in the divider color, so they show also where a color"
            " theme's panels and frame are one color"),
          setting_switch(&t->settings.panel_outline, apply_theme));
  add_row(grid, &row, _("Vertical tab bar width (px)"),
          _("The left panels' icon column (Interface: Vertical left tab bar); its icons grow with it. 0: as wide as"
            " its icons"),
          setting_spin(&t->settings.vertical_bar_width, 0, 120, apply_theme));
  add_row(
      grid, &row, _("Divider color"),
      _("The line's or the dots' color for the current color theme (each theme keeps its own); Theme: the color theme's own"),
      divider_color(t));
  add_row(grid, &row, _("Selection opacity (%)"),
          _("How strongly the editors' selection shows over the text, in the theme's accent color"),
          setting_spin(&t->settings.selection_opacity, 0, 100, editor_view_set_selection));
  add_row(grid, &row, _("Editor font"), _("Editors and the terminal"), font_for(&t->settings.font, TRUE));
  add_row(grid, &row, _("Files panel font"), _("The names in the Files panel and Open Tabs"),
          font_for(&t->settings.files_font, FALSE));
  add_row(grid, &row, _("Interface font"),
          _("Menus, panels, the status bar and dialogs; System: the desktop's interface font"), interface_font_row(t));
  add_row(grid, &row, _("Text size (%)"), _("Also Ctrl+= and Ctrl+-"),
          spin_for(50, 300, 10, t->settings.font_scale * 100, G_CALLBACK(on_text_size)));
  add_row(grid, &row, _("Preview size (%)"), _("Markdown previews; also Ctrl+= and Ctrl+- in a preview tab"),
          spin_for(50, 300, 10, t->settings.preview_scale * 100, G_CALLBACK(on_preview_size)));
  if (has_preview("index.html")) /* built with WebKitGTK */
    add_row(grid, &row, _("HTML preview size (%)"), _("HTML previews; also Ctrl+= and Ctrl+- in an HTML preview tab"),
            spin_for(50, 300, 10, t->settings.html_preview_scale * 100, G_CALLBACK(on_html_preview_size)));
  add_row(grid, &row, _("Web images in previews"),
          _("Markdown previews fetch the images their text links on the web (badges, screenshots); off: "
            "nothing is fetched, the image's text shows"),
          setting_switch(&t->settings.web_images, NULL));
  add_row(grid, &row, _("Markdown previews in one tab"),
          _("One tab shows the Markdown previews in turn and follows the Markdown file shown in an editor; off: "
            "each preview opens in a tab of its own"),
          setting_switch(&t->settings.markdown_single, NULL));
  if (has_preview("index.html")) /* built with WebKitGTK */
    add_row(grid, &row, _("HTML previews in new tabs"),
            _("Each HTML preview opens in a tab of its own; off: one tab shows them in turn and follows the HTML file "
              "shown in an editor, as each costs memory (\"Open Preview in New Tab\" opens another one anyway)"),
            setting_switch(&t->settings.html_new_tabs, NULL));
}

static void fill_interface(App *t, GtkGrid *grid, int row)
{
  add_row(grid, &row, _("Menu bar"), _("Off: the menus open from t-code's icon in the title bar"),
          setting_switch(&t->settings.menu_bar, apply_interface));
  add_row(grid, &row, _("Menu titles"), _("The menu bar's Files, T-Code, ...: names, icons or both"),
          setting_choice(&t->settings.menu_titles,
                         (const char *const[]){ _("Names"), _("Icons"), _("Icons and names"), NULL }, apply_interface));
  add_row(grid, &row, _("Status bar"), _("The bar along the window's bottom"),
          setting_switch(&t->settings.status_bar, apply_interface));
  add_row(grid, &row, _("Build and Run buttons"), _("In the status bar; Ctrl+Shift+B and Ctrl+F5 work without them"),
          setting_switch(&t->settings.build_buttons, apply_interface));
  add_row(grid, &row, _("Vertical left tab bar"),
          _("The left panels' icons in a column along the window's edge, not in a row over them (also their"
            " right-click menu)"),
          setting_switch(&t->settings.left_vertical, docks_apply_orientation));
  add_row(grid, &row, _("Sidebar buttons"), _("The title bar's buttons that show or hide the sides"),
          setting_switch(&t->settings.side_buttons, apply_interface));
  add_row(grid, &row, _("Search bar"),
          _("In the title bar: files by name, commands after '#'; Ctrl+P and Ctrl+Shift+P work without it"),
          setting_switch(&t->settings.search_bar, apply_interface));
  add_heading(grid, &row, _("Panels"));
  /* clang-format off */
  static const char *const panel_titles[PANELS][2] = {
    { N_("Files"), NULL },
    { N_("Source Control"), N_("Off: no git in the background either (no branch, file colors, diff marks or line blame)") },
    { N_("Search"), NULL }, { N_("Terminal"), N_("Build and Run still type into it") }, { N_("Debug"), NULL },
    { N_("Run and Debug"), NULL }, { N_("Problems"), NULL }, { N_("Outline"), NULL }, { N_("Hierarchy"), NULL },
    { N_("Testing"), NULL }, { N_("Plugins"), NULL },
  };
  /* clang-format on */
  for (int i = 0; i < PANELS; i++) {
    GtkWidget *toggle = gtk_switch_new();
    gtk_switch_set_active(GTK_SWITCH(toggle), panel_enabled(t, panel_names[i]));
    g_signal_connect(toggle, "notify::active", G_CALLBACK(on_panel_switch), GINT_TO_POINTER(i));
    add_row(grid, &row, _(panel_titles[i][0]),
            panel_titles[i][1] ? _(panel_titles[i][1]) : _("Off: it opens nowhere, its shortcut does nothing"), toggle);
  }
}

static void fill_c(App *t, GtkGrid *grid, int row)
{
  add_row(grid, &row, _("Format on save"),
          _("Ctrl+S formats C and C++ files with clangd first (the project's .clang-format); autosave does not"),
          setting_switch(&t->settings.format_on_save, NULL));
  add_row(grid, &row, _("clang-tidy checks"),
          _("clangd also reports what the project's .clang-tidy asks for (more CPU while typing)"),
          setting_switch(&t->settings.clang_tidy, lsp_restart_clangd));
  add_row(grid, &row, _("Debug with lldb-dap"),
          _("F5 debugs C, C++ and Rust with lldb-dap instead of gdb (gdb when lldb-dap is not installed)"),
          setting_switch(&t->settings.lldb, NULL));
  add_heading(grid, &row, _("clangd: memory and speed"));
  add_row(grid, &row, _("Presets"),
          _("t-code's defaults are the smallest measured without losing speed: on a C++ project with Eigen, 25 files"
            " took clangd from 1000-1190 MB to 550 MB, its index the same. Plain clangd: clangd and glibc as they"
            " come. Each change starts clangd again"),
          preset_buttons());
  add_row(grid, &row, _("Background index"),
          _("The whole project indexed: references, symbols and call hierarchy across files not opened. Off: about"
            " 40 % less memory, those see open files only. t-code: on · clangd: on"),
          setting_switch(&t->settings.clangd.background_index, restart_clangd_later));
  add_row(grid, &row, _("Worker threads"),
          _("-j: each thread grows memory of its own; 1 takes about 10 % less and opens files twice as slowly. 0:"
            " every core. t-code: 2 · clangd: every core"),
          setting_spin(&t->settings.clangd.threads, 0, 256, restart_clangd_later));
  add_row(grid, &row, _("Compiled headers on disk"),
          _("--pch-storage=disk: each open file's headers, compiled (10-40 MB in C++), in a file instead of clangd's"
            " memory. t-code: on · clangd: off"),
          setting_switch(&t->settings.clangd.pch_on_disk, restart_clangd_later));
  add_row(grid, &row, _("Those files in t-code's cache"),
          _("~/.cache/t-code/preambles, not /tmp, which is RAM on many systems (tmpfs); what a stopped clangd left is"
            " deleted. t-code: on · clangd: /tmp"),
          setting_switch(&t->settings.clangd.preamble_dir, restart_clangd_later));
  add_row(grid, &row, _("Result limit"),
          _("At most this many completions and references. 0: clangd's own. t-code: 50 · clangd: 100"),
          setting_spin(&t->settings.clangd.limit_results, 0, 10000, restart_clangd_later));
  add_row(grid, &row, _("Give back freed memory"), _("--malloc-trim, now and then. t-code: on · clangd: on"),
          setting_switch(&t->settings.clangd.malloc_trim, restart_clangd_later));
  add_row(grid, &row, _("Malloc arenas"),
          _("glibc's: each holds the memory freed in it, so more of them keep more. 0: glibc's own. t-code: 1 ·"
            " glibc: 8 per core"),
          setting_spin(&t->settings.clangd.arenas, 0, 64, restart_clangd_later));
  add_row(grid, &row, _("mmap threshold (KB)"),
          _("Blocks from this size get memory of their own, given back when freed. 0: glibc's own, which moves up"
            " to 32 MB and leaves clangd about twice the size. t-code: 64 · glibc: 128, moving"),
          setting_spin(&t->settings.clangd.mmap_threshold_kb, 0, 32768, restart_clangd_later));
  GtkWidget *extra = gtk_entry_new();
  gtk_editable_set_text(GTK_EDITABLE(extra), t->settings.clangd.extra ? t->settings.clangd.extra : "");
  gtk_entry_set_placeholder_text(GTK_ENTRY(extra), "--header-insertion=never");
  gtk_widget_set_size_request(extra, 240, -1);
  g_signal_connect(extra, "changed", G_CALLBACK(on_clangd_extra), NULL);
  add_row(grid, &row, _("Extra flags"), _("More clangd flags, as in a shell; after t-code's, so they win"), extra);
}

static void fill_servers(App *t, GtkGrid *grid, int row)
{
  add_row(
      grid, &row, _("Stop when hidden (s)"),
      _("Seconds a server keeps running while no tab of its files is shown; it starts again when one is shown"
        " (its memory goes back meanwhile). A plugin's server may choose its own. t-code: 120 · -1: keep it running"),
      setting_spin(&t->settings.server_hidden, -1, 86400, NULL));
  add_row(grid, &row, _("Stop when unused (s)"),
          _("Seconds a server keeps running after the last tab of its files closes (an open tab keeps it running);"
            " 30 by default. Type -1 to keep it running"),
          setting_spin(&t->settings.server_idle, -1, 86400, lsp_idle_changed));
  add_row(grid, &row, _("Files open on a server"),
          _("The other tabs are closed on their server until shown: each open file costs memory (a C++ file's"
            " headers 10-40 MB in clangd). t-code: 5"),
          setting_spin(&t->settings.server_open_files, 1, 100, NULL));
  add_row(grid, &row, _("Restart when grown by (MB)"),
          _("A quiet server this far above where it settled (or a quarter, if more) starts again once files were"
            " closed: memory it freed stays taken until it exits. Not gopls or rust-analyzer. 0: never. t-code: 150"),
          setting_spin(&t->settings.server_restart_mb, 0, 100000, NULL));
  for (int kind = 0; kind < SERVER_NONE; kind++) {
    GtkWidget *toggle = gtk_switch_new();
    gtk_switch_set_active(GTK_SWITCH(toggle), server_enabled(t, kind));
    g_signal_connect(toggle, "notify::active", G_CALLBACK(on_server_switch), GUINT_TO_POINTER(kind));
    char *note = g_strdup_printf(_("%s. Off: a plugin's server for these files takes over, if one has any"),
                                 _(server_title(kind)));
    add_row(grid, &row, server_id(kind), note, toggle);
    g_free(note);
  }
}

static void fill_keys(App *t, GtkGrid *grid, int row)
{
  gtk_grid_attach(grid, keybinds_editor(t), 0, row++, 2, 1);
}

static void fill_files(App *t G_GNUC_UNUSED, GtkGrid *grid, int row)
{
  add_row(grid, &row, _("Settings file"), _("settings.ini: these settings, each with a note"),
          open_button(open_settings_file));
  add_row(grid, &row, _("Theme CSS"), _("theme.css: your own CSS over t-code's look (colors, corners, sizes)"),
          open_button(open_user_theme));
  add_row(grid, &row, _("Editor colors"), _("Your copy of the editor's color scheme (dark-classic.xml)"),
          open_button(open_editor_colors));
  add_row(grid, &row, _("Plugins folder"), _("Installed plugins (~/.config/t-code/plugins)"),
          open_button(open_plugins_folder));
}

static const struct {
  const char *name, *title;
  void (*fill)(App *t, GtkGrid *grid, int row);
} pages[] = {
  { "general", N_("General"), fill_general },
  { "editor", N_("Editor"), fill_editor },
  { "indentation", N_("Indentation"), fill_indentation },
  { "appearance", N_("Appearance"), fill_appearance },
  { "interface", N_("Interface"), fill_interface },
  { "c", N_("C / C++"), fill_c },
  { "servers", N_("Language Servers"), fill_servers },
  { "keys", N_("Keyboard Shortcuts"), fill_keys },
  { "files", N_("Edit by Hand"), fill_files },
};

/* A page of the window: its grid of rows (its heading in it), scrolling when the window is smaller. */
static void add_page(GtkStack *stack, const char *name, const char *title)
{
  GtkWidget *grid = gtk_grid_new(), *scroll = gtk_scrolled_window_new();
  int row = 0;

  gtk_grid_set_row_spacing(GTK_GRID(grid), 10);
  gtk_grid_set_column_spacing(GTK_GRID(grid), 24);
  gtk_widget_set_margin_start(grid, 24);
  gtk_widget_set_margin_end(grid, 24);
  gtk_widget_set_margin_bottom(grid, 24);
  add_heading(GTK_GRID(grid), &row, title);
  gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
  gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), grid);
  g_object_set_data(G_OBJECT(scroll), "t-code-empty", grid);
  gtk_stack_add_titled(stack, scroll, name, title);
}

/* The page shown gets its rows, if it has none yet. */
static void show_page_rows(App *t, GtkStack *stack)
{
  GtkWidget *page = gtk_stack_get_visible_child(stack);
  GtkGrid *grid = page ? g_object_steal_data(G_OBJECT(page), "t-code-empty") : NULL;

  for (gsize i = 0; grid && i < G_N_ELEMENTS(pages); i++)
    if (strcmp(pages[i].name, gtk_stack_get_visible_child_name(stack)) == 0)
      pages[i].fill(t, grid, 1);
}

/* The page shown changed: it is the one the window opens on next time. */
static void on_page(GtkStack *stack, GParamSpec *spec G_GNUC_UNUSED, gpointer data G_GNUC_UNUSED)
{
  if (!gtk_stack_get_visible_child(stack)) /* the window goes */
    return;
  g_set_str(&last_page, gtk_stack_get_visible_child_name(stack));
  if (window)
    show_page_rows(g_object_get_data(G_OBJECT(window), "t-code-app"), stack);
}

void show_settings(App *t)
{
  GtkWidget *stack, *sidebar, *panes;
  GtkEventController *keys;

  if (window) {
    gtk_window_present(GTK_WINDOW(window));
    return;
  }
  palette_add_css(css);

  window = gtk_window_new();
  gtk_window_set_title(GTK_WINDOW(window), _("Settings"));
  gtk_window_set_transient_for(GTK_WINDOW(window), t->window);
  gtk_widget_add_css_class(window, "tcode-dialog");          /* window/theme.c: its edge */
  gtk_window_set_default_size(GTK_WINDOW(window), 720, 480); /* a long page scrolls */
  gtk_widget_add_css_class(window, "tcode-settings");
  g_object_set_data(G_OBJECT(window), "t-code-app", t);
  g_object_add_weak_pointer(G_OBJECT(window), (gpointer *)&window);
  stack = gtk_stack_new();
  gtk_widget_set_hexpand(stack, TRUE);

  for (gsize i = 0; i < G_N_ELEMENTS(pages); i++)
    add_page(GTK_STACK(stack), pages[i].name, _(pages[i].title));
  if (last_page && gtk_stack_get_child_by_name(GTK_STACK(stack), last_page))
    gtk_stack_set_visible_child_name(GTK_STACK(stack), last_page);
  show_page_rows(t, GTK_STACK(stack));
  g_signal_connect(stack, "notify::visible-child", G_CALLBACK(on_page), NULL);
  sidebar = gtk_stack_sidebar_new();
  gtk_stack_sidebar_set_stack(GTK_STACK_SIDEBAR(sidebar), GTK_STACK(stack));
  panes = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
  gtk_box_append(GTK_BOX(panes), sidebar);
  gtk_box_append(GTK_BOX(panes), stack);
  gtk_window_set_child(GTK_WINDOW(window), panes);
  keys = gtk_shortcut_controller_new(); /* Escape closes it */
  gtk_shortcut_controller_add_shortcut(
      GTK_SHORTCUT_CONTROLLER(keys),
      gtk_shortcut_new(gtk_keyval_trigger_new(GDK_KEY_Escape, 0), gtk_named_action_new("window.close")));
  gtk_widget_add_controller(window, keys);
  gtk_window_present(GTK_WINDOW(window));
}

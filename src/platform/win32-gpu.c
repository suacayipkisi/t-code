/*
 * Drawing on the graphics card on Windows, GTK's side of it (see win32-gpu.h).
 */
#include "platform/win32-gpu.h"

#ifdef G_OS_WIN32

/* The first words of GTK 4.24's GdkDisplayPrivate: gl_context and gl_error, then with EGL (MSYS2's
 * build has it) egl_display, egl_config and egl_config_high_depth, then the bits rgba, composited,
 * shadow_width and input_shapes. Both places are tried; a word is taken only when its four bits are
 * what the public getters say. */
#define SHADOW_BIT 4u

gboolean win32_gpu_no_client_shadow(GdkDisplay *display)
{
  static const int pointers_before[] = { 5, 2 };
  gpointer klass = g_type_class_ref(GDK_TYPE_DISPLAY);
  gint offset = g_type_class_get_instance_private_offset(klass);
  guint want = (gdk_display_is_rgba(display) ? 1u : 0u) | (gdk_display_is_composited(display) ? 2u : 0u) |
               (gdk_display_supports_shadow_width(display) ? SHADOW_BIT : 0u) |
               (gdk_display_supports_input_shapes(display) ? 8u : 0u);

  g_type_class_unref(klass);
  if (!(want & SHADOW_BIT))
    return TRUE;
  for (guint i = 0; i < G_N_ELEMENTS(pointers_before); i++) {
    guint *bits = (guint *)((char *)display + offset + pointers_before[i] * (int)sizeof(gpointer));
    if ((*bits & 0xf) != want)
      continue;
    *bits &= ~SHADOW_BIT;
    if (!gdk_display_supports_shadow_width(display) && gdk_display_is_rgba(display) == !!(want & 1) &&
        gdk_display_is_composited(display) == !!(want & 2))
      return TRUE;
    *bits |= SHADOW_BIT; /* not that bit after all */
  }
  return FALSE;
}

/* What Direct Composition would show black, gone: a window's shadow and rounded corners (it is resized
 * from its 3 px padding and 1 px border, inside it), and a menu's or tooltip's. Above the user's theme. */
static const char *const css = "window.csd { box-shadow: none; border-radius: 0; margin: 0; padding: 3px;"
                               "  border: 1px solid var(--tc-border-strong); background: var(--tc-frame); }"
                               "window.csd.maximized, window.csd.fullscreen { padding: 0; border: none; }"
                               "popover > contents, popover.background > contents, GtkSourceAssistant > contents"
                               "  { box-shadow: none; border-radius: 0; }"
                               "tooltip, tooltip.background { box-shadow: none; border-radius: 0; }";

/* A popover's arrow sits in a transparent corner of its surface: none. */
static gboolean no_arrow(GSignalInvocationHint *hint G_GNUC_UNUSED, guint n, const GValue *values,
                         gpointer data G_GNUC_UNUSED)
{
  GObject *widget = n ? g_value_get_object(&values[0]) : NULL;

  if (GTK_IS_POPOVER(widget) && gtk_popover_get_has_arrow(GTK_POPOVER(widget)))
    gtk_popover_set_has_arrow(GTK_POPOVER(widget), FALSE);
  return TRUE; /* stay */
}

void win32_gpu_look(GdkDisplay *display)
{
  static gboolean done;

  if (done || !win32_gpu_drawing())
    return;
  done = TRUE;
  if (!win32_gpu_no_client_shadow(display))
    g_warning("GTK's shadow flag was not where it was looked for: windows may show a black edge (GTK %u.%u.%u)",
              gtk_get_major_version(), gtk_get_minor_version(), gtk_get_micro_version());
  GtkCssProvider *provider = gtk_css_provider_new();
  gtk_css_provider_load_from_string(provider, css);
  gtk_style_context_add_provider_for_display(display, GTK_STYLE_PROVIDER(provider),
                                             GTK_STYLE_PROVIDER_PRIORITY_USER + 1);
  g_object_unref(provider);
  g_signal_add_emission_hook(g_signal_lookup("realize", GTK_TYPE_WIDGET), 0, no_arrow, NULL, NULL);
}

#endif /* G_OS_WIN32 */

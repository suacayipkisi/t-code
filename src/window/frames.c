#include "window/frames.h"

#include <stdlib.h>

#define FRAMES_DATA "tcode-frames"
#define MAX_SAMPLES 100000      /* per kind: some minutes of frames at 120 Hz */
#define CONTINUOUS (100 * 1000) /* µs: frames closer than this follow each other */

typedef struct {
  GdkFrameClock *clock;
  GtkEventController *keys;
  gulong before, after;
  gint64 started;                /* the current frame's start, 0 between frames */
  gint64 last_start;             /* the previous frame's */
  gint64 key_pressed;            /* a key press waiting for its frame, 0 for none */
  GArray *work, *interval, *key; /* gint64 µs */
} Frames;

static void add_sample(GArray *samples, gint64 value)
{
  if (samples->len < MAX_SAMPLES)
    g_array_append_val(samples, value);
}

static void on_before_paint(GdkFrameClock *clock G_GNUC_UNUSED, Frames *f)
{
  gint64 now = g_get_monotonic_time();

  if (f->last_start && now - f->last_start < CONTINUOUS)
    add_sample(f->interval, now - f->last_start);
  f->started = f->last_start = now;
}

static void on_after_paint(GdkFrameClock *clock G_GNUC_UNUSED, Frames *f)
{
  gint64 now = g_get_monotonic_time();

  if (f->started)
    add_sample(f->work, now - f->started);
  f->started = 0;
  if (f->key_pressed) {
    add_sample(f->key, now - f->key_pressed);
    f->key_pressed = 0;
  }
}

static gboolean on_key_pressed(GtkEventControllerKey *keys G_GNUC_UNUSED, guint keyval G_GNUC_UNUSED,
                               guint keycode G_GNUC_UNUSED, GdkModifierType state G_GNUC_UNUSED, Frames *f)
{
  if (!f->key_pressed) /* key repeat faster than frames: the first press waits longest */
    f->key_pressed = g_get_monotonic_time();
  return GDK_EVENT_PROPAGATE;
}

/* Freed with the window too: the key controller then goes with it, only the clock is let go. */
static void frames_free(gpointer data)
{
  Frames *f = data;

  g_signal_handler_disconnect(f->clock, f->before);
  g_signal_handler_disconnect(f->clock, f->after);
  g_object_unref(f->clock);
  g_array_unref(f->work);
  g_array_unref(f->interval);
  g_array_unref(f->key);
  g_free(f);
}

gboolean frames_start(GtkWindow *window)
{
  GdkFrameClock *clock = gtk_widget_get_frame_clock(GTK_WIDGET(window));
  Frames *f, *old = g_object_get_data(G_OBJECT(window), FRAMES_DATA);

  if (!clock)
    return FALSE;
  if (old)
    gtk_widget_remove_controller(GTK_WIDGET(window), old->keys);
  f = g_new0(Frames, 1);
  f->clock = g_object_ref(clock);
  f->work = g_array_new(FALSE, FALSE, sizeof(gint64));
  f->interval = g_array_new(FALSE, FALSE, sizeof(gint64));
  f->key = g_array_new(FALSE, FALSE, sizeof(gint64));
  f->before = g_signal_connect(clock, "before-paint", G_CALLBACK(on_before_paint), f);
  f->after = g_signal_connect_after(clock, "after-paint", G_CALLBACK(on_after_paint), f);
  f->keys = gtk_event_controller_key_new();
  gtk_event_controller_set_propagation_phase(f->keys, GTK_PHASE_CAPTURE);
  g_signal_connect(f->keys, "key-pressed", G_CALLBACK(on_key_pressed), f);
  gtk_widget_add_controller(GTK_WIDGET(window), f->keys);
  g_object_set_data_full(G_OBJECT(window), FRAMES_DATA, f, frames_free); /* frees the old one */
  return TRUE;
}

static int compare_samples(const void *a, const void *b)
{
  gint64 x = *(const gint64 *)a, y = *(const gint64 *)b;
  return (x > y) - (x < y);
}

/* Milliseconds with one decimal, a point whatever the locale. */
static void append_ms(GString *line, const char *name, gint64 us)
{
  char number[G_ASCII_DTOSTR_BUF_SIZE];

  g_string_append_printf(line, " %s=%s", name, g_ascii_formatd(number, sizeof number, "%.1f", us / 1000.0));
}

/* " <count>=N <kind>_p50=… <kind>_p95=… <kind>_p99=… <kind>_max=…" (only the count when there is none). */
static void append_stats(GString *line, const char *count, const char *kind, GArray *samples)
{
  static const struct {
    const char *name;
    int per_mille;
  } points[] = { { "p50", 500 }, { "p95", 950 }, { "p99", 990 }, { "max", 1000 } };
  guint n = samples->len;

  g_string_append_printf(line, "%s%s=%u", line->len ? " " : "", count, n);
  if (!n)
    return;
  qsort(samples->data, n, sizeof(gint64), compare_samples);
  for (size_t i = 0; i < G_N_ELEMENTS(points); i++) {
    guint rank = (guint)(((guint64)n * points[i].per_mille + 999) / 1000); /* nearest rank, 1-based */
    char *name = g_strdup_printf("%s_%s", kind, points[i].name);
    append_ms(line, name, g_array_index(samples, gint64, MAX(rank, 1) - 1));
    g_free(name);
  }
}

char *frames_stop(GtkWindow *window)
{
  Frames *f = g_object_get_data(G_OBJECT(window), FRAMES_DATA);
  GString *line;

  if (!f)
    return NULL;
  gtk_widget_remove_controller(GTK_WIDGET(window), f->keys);
  line = g_string_new(NULL);
  append_stats(line, "frames", "work", f->work);
  append_stats(line, "intervals", "interval", f->interval);
  append_stats(line, "keys", "key", f->key);
  g_object_set_data(G_OBJECT(window), FRAMES_DATA, NULL);
  return g_string_free(line, FALSE);
}

/*
 * Preview tabs (Ctrl+Shift+V, or "Open Preview" in the file manager). Markdown: md4c parses the
 * file and it is shown as styled text in a read-only GtkTextView (no browser engine), TeX math
 * included. HTML: a WebKitGTK view (web.c). Both follow the file as it is saved.
 */
#pragma once

#include "app.h"

/* Whether path's extension is a Markdown one (.md, .markdown, ...). */
gboolean is_markdown(const char *path);

/* Whether path's extension is an HTML one (.html, .htm, .xhtml). Its preview is a WebKitGTK view (web.c), one
 * tab for them all unless asked for more; it opens in an editor like any text file. */
gboolean is_html(const char *path);

/* Opens path in the system's default program for it (the web browser, for an HTML file); a failure says so in
 * the status bar. Works without WebKitGTK. */
void open_in_browser(App *t, const char *path);

/* Whether path is an image t-code shows instead of editing (.png, .jpg, .gif, .webp, ...; not .svg, which
 * is text: it opens in an editor and has a preview). */
gboolean is_image(const char *path);

/* Whether path has a preview: Markdown, SVG drawn, and HTML when built with WebKitGTK. */
gboolean has_preview(const char *path);

/* Opens a preview of path in a new tab, or switches to the one that shows it already. An HTML file's preview
 * takes over the HTML preview tab (unless settings.html_new_tabs), a Markdown file's the Markdown one when
 * settings.markdown_single is on. */
void open_preview(App *t, const char *path);
/* The same, but the preview goes into a tab of its own instead of taking one over. */
void open_preview_in_new_tab(App *t, const char *path);
/* Whether "Open Preview in New Tab" differs from "Open Preview" for path: its previews share a tab. */
gboolean preview_shares_tab(App *t, const char *path);
/* tab became the current one: when it is an editor of an HTML (or, with settings.markdown_single, Markdown)
 * file, the preview tab those share shows that file, so it need not be opened again for each. */
void preview_follow_editor(App *t, Tab *tab);

/* tab's file is at path now: the preview follows it there. */
void preview_moved(Tab *tab, const char *path);

/* The preview's zoom for the window's text size. */
void preview_set_zoom(Tab *tab, double scale);
/* Whether tab is an HTML preview (WebKit), not a Markdown one. */
gboolean preview_is_web(Tab *tab);

/* The color theme changed: the preview is shown again in its colors. */
void preview_restyle(Tab *tab);

/* A Markdown text shown like a preview (a plugin's view): its widget (a scrolled window) in *widget,
 * the Preview freed with it. dir: where its relative links and images are. Empty at first ... */
Preview *preview_text_new(App *t, const char *dir, GtkWidget **widget);
/* ... its text replaced (append: added to the end, as streamed text is), shown again shortly, its
 * end kept in view when it was; the text it shows. */
void preview_text_set(Preview *p, const char *markdown, gboolean append);
const char *preview_text(Preview *p);
/* The text's view goes to its end and follows it again (the user sent a message: the answer comes there). */
void preview_text_follow(Preview *p);
/* A link clicked in a text's preview goes to func first; it answers TRUE when it took the link (not followed
 * then). */
typedef gboolean (*PreviewLinkFunc)(const char *url, gpointer data);
void preview_text_on_link(Preview *p, PreviewLinkFunc func, gpointer data);
/* The color theme changed: the texts' previews take its colors. */
void preview_restyle_texts(void);

/* Frees a preview; its tab is going. */
void preview_free(Preview *preview);

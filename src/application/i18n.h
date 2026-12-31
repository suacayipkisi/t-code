/*
 * Translations (GLib only): gettext's .mo files (po/<language>.po, compiled by msgfmt), read by t-code itself
 * rather than through libc's gettext, so the language picked in Settings changes t-code alone: nothing in
 * the environment changes, and the shells, compilers and language servers t-code starts keep the user's.
 *
 * Mark text for translation with _("…"), text in static tables with N_("…") (then _() where it is shown),
 * text needing a context with C_("menu bar", "…") (NC_ in tables, then i18n_context()),
 * and counted text with i18n_plural("%d file", "%d files", n). xgettext finds these (make pot).
 * Log messages and identifiers (command names in keybindings.ini, socket commands) stay in English.
 */
#pragma once

#include <glib.h>

/* The catalog's name: <locale dir>/<language>/LC_MESSAGES/t-code.mo. */
#define I18N_DOMAIN "t-code"

/* Loads the catalog for language ("tr"), or for the system's languages (LANGUAGE, LC_ALL, LC_MESSAGES,
 * LANG, as g_get_language_names() lists them) when it is NULL or empty. English needs no catalog: "en"
 * (or a language without one) leaves every text as written. Call once, before any window is built. */
void i18n_init(const char *language);

/* The same from one .mo file, for tests (NULL: none, English). */
void i18n_load_file(const char *path);

/* The language of the catalog in use ("tr"), or "en" when there is none. */
const char *i18n_language(void);

/* msgid's translation, or msgid itself. */
const char *i18n_text(const char *msgid);

/* The translation of singular / plural for n (the catalog's Plural-Forms), else English's rule. */
const char *i18n_plural(const char *singular, const char *plural, unsigned long n);

/* text in capitals by the rules of the catalog's language, not the system's (free it): i is İ in Turkish, and I in
 * English on a Turkish system too. */
char *i18n_upper(const char *text);

/* The English text a translation came from (a menu's icon is found by its English label), or translated itself
 * when it is no translation in the catalog. Slow (every entry): for menus, not for every row. */
const char *i18n_original(const char *translated);

/* The languages with a catalog next to t-code (their codes, "tr", sorted), English not among them. */
GStrv i18n_languages(void);

/* A language's own name ("Türkçe") for Settings, or the code itself when t-code does not know it. */
const char *i18n_language_name(const char *code);

/* The value of a Plural-Forms expression ("(n != 1)") for n; exported for its tests. -1 when it cannot be read. */
long i18n_plural_eval(const char *expression, unsigned long n);

/* key: a context and the text, "context\004text" (gettext's msgctxt), for text that needs two translations
 * ("Files" the menu, "Files" the panel). Its translation, or the text after the context. */
const char *i18n_context(const char *key);

#define _(text) i18n_text(text)
#define N_(text) (text)
#define C_(context, text) i18n_context(context "\004" text)
#define NC_(context, text) (context "\004" text)

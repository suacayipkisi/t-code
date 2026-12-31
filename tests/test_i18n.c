/* Tests for src/application/i18n.c: .mo files made by msgfmt from a small .po, read back; Plural-Forms
 * expressions; a broken file. GLib only. */
#include "application/i18n.h"

#include <glib.h>
#include <glib/gstdio.h>

static char *dir;

static void remove_tree(const char *path)
{
  GDir *folder = g_dir_open(path, 0, NULL);
  const char *name;

  while (folder && (name = g_dir_read_name(folder))) {
    char *child = g_build_filename(path, name, NULL);
    remove_tree(child);
    g_free(child);
  }
  if (folder)
    g_dir_close(folder);
  g_remove(path);
}

/* <dir>/<code>/LC_MESSAGES/t-code.mo from po (a .po file's text), by msgfmt; its path. */
static char *compile(const char *code, const char *po)
{
  char *folder = g_build_filename(dir, code, "LC_MESSAGES", NULL), *source = g_build_filename(dir, "in.po", NULL);
  char *mo = g_build_filename(folder, I18N_DOMAIN ".mo", NULL), *err = NULL;
  int status = 0;

  g_mkdir_with_parents(folder, 0755);
  g_assert_true(g_file_set_contents(source, po, -1, NULL));
  g_assert_true(g_spawn_sync(NULL, (char *[]){ "msgfmt", "-o", mo, source, NULL }, NULL, G_SPAWN_SEARCH_PATH, NULL,
                             NULL, NULL, &err, &status, NULL));
  if (!g_spawn_check_wait_status(status, NULL))
    g_error("msgfmt: %s", err);
  g_free(err);
  g_free(source);
  g_free(folder);
  return mo;
}

static const char *const turkish = "msgid \"\"\n"
                                   "msgstr \"\"\n"
                                   "\"Content-Type: text/plain; charset=UTF-8\\n\"\n"
                                   "\"Plural-Forms: nplurals=2; plural=(n != 1);\\n\"\n"
                                   "\n"
                                   "msgid \"Open Folder…\"\n"
                                   "msgstr \"Klasör Aç…\"\n"
                                   "\n"
                                   "msgctxt \"menu bar\"\n"
                                   "msgid \"Files\"\n"
                                   "msgstr \"Dosya\"\n"
                                   "\n"
                                   "msgid \"Files\"\n"
                                   "msgstr \"Dosyalar\"\n"
                                   "\n"
                                   "msgid \"Save\"\n"
                                   "msgstr \"Kaydet\"\n"
                                   "\n"
                                   "msgid \"Not translated yet\"\n"
                                   "msgstr \"\"\n"
                                   "\n"
                                   "msgid \"%d file\"\n"
                                   "msgid_plural \"%d files\"\n"
                                   "msgstr[0] \"%d dosya\"\n"
                                   "msgstr[1] \"%d dosya (çok)\"\n";

/* Text found, text missing, an empty translation, plural forms; the language from the folder name. */
static void test_catalog(void)
{
  char *mo = compile("tr", turkish);

  i18n_load_file(mo);
  g_assert_cmpstr(i18n_language(), ==, "tr");
  g_assert_cmpstr(_("Open Folder…"), ==, "Klasör Aç…");
  g_assert_cmpstr(_("Save"), ==, "Kaydet");
  g_assert_cmpstr(_("Nowhere in the catalog"), ==, "Nowhere in the catalog");
  g_assert_cmpstr(_("Not translated yet"), ==, "Not translated yet");
  g_assert_cmpstr(_(""), ==, "");
  g_assert_cmpstr(i18n_plural("%d file", "%d files", 1), ==, "%d dosya");
  g_assert_cmpstr(i18n_plural("%d file", "%d files", 3), ==, "%d dosya (çok)");
  g_assert_cmpstr(i18n_plural("%d tab", "%d tabs", 3), ==, "%d tabs");
  g_assert_cmpstr(i18n_plural("%d tab", "%d tabs", 1), ==, "%d tab");
  g_assert_cmpstr(i18n_original("Kaydet"), ==, "Save");
  g_assert_cmpstr(C_("menu bar", "Files"), ==, "Dosya");
  g_assert_cmpstr(_("Files"), ==, "Dosyalar");
  g_assert_cmpstr(C_("menu bar", "Help"), ==, "Help"); /* not in the catalog: the text alone */
  g_assert_cmpstr(i18n_original("Unknown"), ==, "Unknown");

  i18n_load_file(NULL); /* English */
  g_assert_cmpstr(i18n_language(), ==, "en");
  g_assert_cmpstr(_("Save"), ==, "Save");
  g_assert_cmpstr(i18n_plural("%d file", "%d files", 3), ==, "%d files");
  g_assert_cmpstr(C_("menu bar", "Files"), ==, "Files");
  g_free(mo);
}

/* A language with three forms takes the one its Plural-Forms picks. */
static void test_three_forms(void)
{
  char *mo = compile("ru", "msgid \"\"\n"
                           "msgstr \"\"\n"
                           "\"Content-Type: text/plain; charset=UTF-8\\n\"\n"
                           "\"Plural-Forms: nplurals=3; plural=(n%10==1 && n%100!=11 ? 0 : n%10>=2 && n%10<=4 && "
                           "(n%100<10 || n%100>=20) ? 1 : 2);\\n\"\n"
                           "\n"
                           "msgid \"%d file\"\n"
                           "msgid_plural \"%d files\"\n"
                           "msgstr[0] \"one\"\n"
                           "msgstr[1] \"few\"\n"
                           "msgstr[2] \"many\"\n");

  i18n_load_file(mo);
  g_assert_cmpstr(i18n_plural("%d file", "%d files", 1), ==, "one");
  g_assert_cmpstr(i18n_plural("%d file", "%d files", 3), ==, "few");
  g_assert_cmpstr(i18n_plural("%d file", "%d files", 5), ==, "many");
  g_assert_cmpstr(i18n_plural("%d file", "%d files", 11), ==, "many");
  g_assert_cmpstr(i18n_plural("%d file", "%d files", 21), ==, "one");
  i18n_load_file(NULL);
  g_free(mo);
}

static void test_plural_eval(void)
{
  g_assert_cmpint(i18n_plural_eval("(n != 1)", 1), ==, 0);
  g_assert_cmpint(i18n_plural_eval("(n != 1)", 0), ==, 1);
  g_assert_cmpint(i18n_plural_eval("0", 7), ==, 0);
  g_assert_cmpint(i18n_plural_eval("n>1", 1), ==, 0);
  g_assert_cmpint(i18n_plural_eval("n > 1", 2), ==, 1);
  g_assert_cmpint(i18n_plural_eval("n==1 ? 0 : n==2 ? 1 : 2", 2), ==, 1);
  g_assert_cmpint(i18n_plural_eval("!(n % 10)", 20), ==, 1);
  g_assert_cmpint(i18n_plural_eval("(n+1)*2 - 1", 3), ==, 7);
  g_assert_cmpint(i18n_plural_eval("n % 0", 3), ==, -1);
  g_assert_cmpint(i18n_plural_eval("(n != 1", 3), ==, -1);
  g_assert_cmpint(i18n_plural_eval("n ? 1", 3), ==, -1);
  g_assert_cmpint(i18n_plural_eval("x", 3), ==, -1);
}

/* Not a .mo file, a cut one, none at all: English, nothing read out of bounds. */
static void test_broken(void)
{
  char *mo = compile("tr", turkish), *contents = NULL, *path = g_build_filename(dir, "broken.mo", NULL);
  gsize length = 0;

  g_assert_true(g_file_get_contents(mo, &contents, &length, NULL));
  g_assert_true(g_file_set_contents(path, contents, (gssize)length / 2, NULL)); /* cut in the middle */
  i18n_load_file(path);
  g_assert_cmpstr(_("Save"), ==, "Save"); /* its strings point past the end: ignored */
  g_assert_cmpstr(_("Open Folder…"), ==, "Open Folder…");

  g_assert_true(g_file_set_contents(path, "not a catalog at all", -1, NULL));
  i18n_load_file(path);
  g_assert_cmpstr(i18n_language(), ==, "en");
  g_assert_cmpstr(_("Save"), ==, "Save");
  i18n_load_file("/nonexistent/t-code.mo");
  g_assert_cmpstr(_("Save"), ==, "Save");
  g_free(contents);
  g_free(path);
  g_free(mo);
}

/* English asked for: no catalog, whatever the system's language. */
static void test_english(void)
{
  i18n_init("en");
  g_assert_cmpstr(i18n_language(), ==, "en");
  g_assert_cmpstr(_("Save"), ==, "Save");
  g_assert_cmpstr(i18n_language_name("tr"), ==, "Türkçe");
  g_assert_cmpstr(i18n_language_name("xx"), ==, "xx");
  char *upper = i18n_upper("Permissions");
  g_assert_cmpstr(upper, ==, "PERMISSIONS");
  g_free(upper);
}

int main(int argc, char **argv)
{
  g_test_init(&argc, &argv, NULL);
  dir = g_dir_make_tmp("t-code-i18n-XXXXXX", NULL);
  g_test_add_func("/i18n/catalog", test_catalog);
  g_test_add_func("/i18n/three-forms", test_three_forms);
  g_test_add_func("/i18n/plural-eval", test_plural_eval);
  g_test_add_func("/i18n/broken", test_broken);
  g_test_add_func("/i18n/english", test_english);
  int status = g_test_run();
  remove_tree(dir);
  g_free(dir);
  return status;
}

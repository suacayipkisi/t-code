/*
 * Translations from gettext .mo files (see i18n.h). The file: a header, then two tables of (length, offset)
 * pairs, the originals sorted by byte order (msgfmt sorts them) and their translations in the same order.
 */
#include "application/i18n.h"

#include <string.h>

static GMappedFile *catalog;
static const char *data;
static gsize size;
static guint32 count, originals, translations;
static gboolean swapped;   /* written on a machine of the other byte order */
static char *plural_forms; /* the header's "plural=…" expression, or NULL */
static char *language;     /* the catalog's, "en" without one */

/* Languages t-code knows the own name of; any other catalog shows its code. */
static const struct {
  const char *code, *name;
} names[] = {
  { "de", "Deutsch" },  { "en", "English" },  { "es", "Español" },
  { "fr", "Français" }, { "it", "Italiano" }, { "pt_BR", "Português (Brasil)" },
  { "ru", "Русский" },  { "tr", "Türkçe" },   { "zh_CN", "简体中文" },
};

static guint32 word_at(gsize offset)
{
  guint32 value;

  if (offset + 4 > size)
    return 0;
  memcpy(&value, data + offset, 4);
  return swapped ? GUINT32_SWAP_LE_BE(value) : value;
}

/* The string table entry i (originals or translations): its text if it lies inside the file. */
static const char *entry(guint32 table, guint32 i, guint32 *length)
{
  guint32 len = word_at(table + 8 * (gsize)i), offset = word_at(table + 8 * (gsize)i + 4);

  if ((gsize)offset + len >= size || data[offset + len] != '\0')
    return NULL;
  if (length)
    *length = len;
  return data + offset;
}

/* The index of msgid among the originals, or -1. */
static long find(const char *msgid)
{
  long low = 0, high = (long)count - 1;

  while (low <= high) {
    long mid = low + (high - low) / 2;
    const char *original = entry(originals, (guint32)mid, NULL);
    int c = original ? strcmp(msgid, original) : -1;
    if (c == 0)
      return mid;
    if (c < 0)
      high = mid - 1;
    else
      low = mid + 1;
  }
  return -1;
}

static void unload(void)
{
  g_clear_pointer(&catalog, g_mapped_file_unref);
  data = NULL;
  size = count = originals = translations = 0;
  g_clear_pointer(&plural_forms, g_free);
}

/* "plural=…;" from the header's Plural-Forms line. */
static void read_header(void)
{
  long i = find("");
  const char *header = i >= 0 ? entry(translations, (guint32)i, NULL) : NULL;
  const char *line = header ? strstr(header, "Plural-Forms:") : NULL;
  const char *plural = line ? strstr(line, "plural=") : NULL;

  if (!plural)
    return;
  plural += strlen("plural=");
  plural_forms = g_strndup(plural, strcspn(plural, ";\n"));
}

/* Maps path when it is a .mo file; TRUE when it is now the catalog. */
static gboolean load(const char *path)
{
  GMappedFile *file = g_mapped_file_new(path, FALSE, NULL);

  if (!file)
    return FALSE;
  unload();
  catalog = file;
  data = g_mapped_file_get_contents(file);
  size = g_mapped_file_get_length(file);
  swapped = FALSE;
  guint32 magic = word_at(0);
  if (magic == 0xde120495)
    swapped = TRUE;
  else if (magic != 0x950412de) {
    unload();
    return FALSE;
  }
  count = word_at(8);
  originals = word_at(12);
  translations = word_at(16);
  if ((gsize)originals + 8 * (gsize)count > size || (gsize)translations + 8 * (gsize)count > size) {
    unload();
    return FALSE;
  }
  read_header();
  return TRUE;
}

/* The folders a catalog may be in, next to the executable: installed (bin/../share/locale, also inside an
 * AppImage or a Flatpak) or the build tree (build/locale). */
static GStrv locale_dirs(void)
{
  char *exe = g_file_read_link("/proc/self/exe", NULL);
  char *dir = exe ? g_path_get_dirname(exe) : g_get_current_dir();
  GStrvBuilder *dirs = g_strv_builder_new();

  g_strv_builder_take(dirs, g_canonicalize_filename("../share/locale", dir));
  g_strv_builder_take(dirs, g_canonicalize_filename("locale", dir));
  g_free(dir);
  g_free(exe);
  GStrv out = g_strv_builder_end(dirs);
  g_strv_builder_unref(dirs);
  return out;
}

static char *catalog_path(const char *dir, const char *code)
{
  return g_build_filename(dir, code, "LC_MESSAGES", I18N_DOMAIN ".mo", NULL);
}

void i18n_load_file(const char *path)
{
  unload();
  g_clear_pointer(&language, g_free);
  if (path && load(path)) {
    char *folder = g_path_get_dirname(path), *parent = g_path_get_dirname(folder);
    language = g_path_get_basename(parent);
    g_free(parent);
    g_free(folder);
  }
}

void i18n_init(const char *wanted)
{
  const char *const *codes = (wanted && *wanted) ? (const char *const[]){ wanted, NULL } : g_get_language_names();
  GStrv dirs = locale_dirs();
  gboolean found = FALSE;

  unload();
  g_clear_pointer(&language, g_free);
  for (int i = 0; codes[i] && !found; i++) {
    if (strcmp(codes[i], "C") == 0 || strcmp(codes[i], "POSIX") == 0 || g_str_has_prefix(codes[i], "en"))
      break; /* English: the text as written */
    for (int d = 0; dirs[d] && !found; d++) {
      char *path = catalog_path(dirs[d], codes[i]);
      if ((found = load(path))) {
        char *code = g_strdup(codes[i]);
        code[strcspn(code, ".@")] = '\0'; /* tr_TR.UTF-8 -> tr_TR */
        language = code;
      }
      g_free(path);
    }
  }
  g_strfreev(dirs);
}

const char *i18n_language(void)
{
  return language ? language : "en";
}

const char *i18n_text(const char *msgid)
{
  long i;
  guint32 length = 0;
  const char *text;

  if (!catalog || !msgid || !*msgid || (i = find(msgid)) < 0)
    return msgid;
  text = entry(translations, (guint32)i, &length);
  return text && length ? text : msgid; /* an empty msgstr: not translated yet */
}

const char *i18n_context(const char *key)
{
  const char *text = i18n_text(key), *mark = strchr(key, '\004');

  return text == key && mark ? mark + 1 : text;
}

const char *i18n_plural(const char *singular, const char *plural, unsigned long n)
{
  long i, form;
  guint32 length = 0;
  const char *text;

  if (!catalog || (i = find(singular)) < 0 || !(text = entry(translations, (guint32)i, &length)) || !length)
    return n == 1 ? singular : plural;
  form = plural_forms ? i18n_plural_eval(plural_forms, n) : (n != 1);
  if (form < 0)
    form = n != 1;
  /* the forms follow each other, each ended by '\0' */
  for (const char *end = text + length; form > 0 && text < end; form--)
    text += strlen(text) + 1;
  return text < data + size && *text ? text : (n == 1 ? singular : plural);
}

char *i18n_upper(const char *text)
{
  gboolean dotted = strcmp(i18n_language(), "tr") == 0 || strcmp(i18n_language(), "az") == 0;
  GString *capitals = g_string_new(text);

  g_string_replace(capitals, "i", dotted ? "İ" : "I", 0);
  char *upper = g_utf8_strup(capitals->str, -1);
  g_string_free(capitals, TRUE);
  return upper;
}

const char *i18n_original(const char *translated)
{
  for (guint32 i = 0; catalog && translated && i < count; i++) {
    const char *text = entry(translations, i, NULL);
    if (text && *text && strcmp(text, translated) == 0) {
      const char *original = entry(originals, i, NULL), *mark = original ? strchr(original, '\004') : NULL;
      return mark ? mark + 1 : original;
    }
  }
  return translated;
}

GStrv i18n_languages(void)
{
  GStrv dirs = locale_dirs();
  GPtrArray *found = g_ptr_array_new();

  for (int d = 0; dirs[d]; d++) {
    GDir *folder = g_dir_open(dirs[d], 0, NULL);
    const char *code;
    while (folder && (code = g_dir_read_name(folder))) {
      char *path = catalog_path(dirs[d], code);
      gboolean known = FALSE;
      for (guint i = 0; i < found->len && !known; i++)
        known = strcmp(found->pdata[i], code) == 0;
      if (!known && g_file_test(path, G_FILE_TEST_IS_REGULAR))
        g_ptr_array_add(found, g_strdup(code));
      g_free(path);
    }
    if (folder)
      g_dir_close(folder);
  }
  g_strfreev(dirs);
  g_ptr_array_sort_values(found, (GCompareFunc)strcmp);
  g_ptr_array_add(found, NULL);
  return (GStrv)g_ptr_array_free(found, FALSE);
}

const char *i18n_language_name(const char *code)
{
  for (gsize i = 0; i < G_N_ELEMENTS(names); i++)
    if (strcmp(names[i].code, code) == 0)
      return names[i].name;
  return code;
}

/* Plural-Forms expressions: C's ?:, ||, &&, == != < > <= >=, + -, * / %, !, parentheses, n and numbers. */
typedef struct {
  const char *at;
  unsigned long n;
  gboolean bad;
} Parse;

static long ternary(Parse *p);

static void spaces(Parse *p)
{
  while (*p->at == ' ' || *p->at == '\t')
    p->at++;
}

static gboolean eat(Parse *p, const char *token)
{
  spaces(p);
  if (strncmp(p->at, token, strlen(token)) != 0)
    return FALSE;
  p->at += strlen(token);
  return TRUE;
}

static long primary(Parse *p)
{
  spaces(p);
  if (eat(p, "!"))
    return !primary(p);
  if (eat(p, "(")) {
    long value = ternary(p);
    if (!eat(p, ")"))
      p->bad = TRUE;
    return value;
  }
  if (*p->at == 'n') {
    p->at++;
    return (long)p->n;
  }
  if (g_ascii_isdigit(*p->at)) {
    char *end;
    long value = strtol(p->at, &end, 10);
    p->at = end;
    return value;
  }
  p->bad = TRUE;
  return 0;
}

static long product(Parse *p)
{
  long value = primary(p);

  for (;;) {
    if (eat(p, "*"))
      value *= primary(p);
    else if (eat(p, "/") || eat(p, "%")) {
      char op = p->at[-1];
      long right = primary(p);
      if (right == 0) {
        p->bad = TRUE;
        return 0;
      }
      value = op == '/' ? value / right : value % right;
    } else
      return value;
  }
}

static long sum(Parse *p)
{
  long value = product(p);

  for (;;) {
    if (eat(p, "+"))
      value += product(p);
    else if (eat(p, "-"))
      value -= product(p);
    else
      return value;
  }
}

static long compare(Parse *p)
{
  long value = sum(p);

  for (;;) {
    if (eat(p, "<="))
      value = value <= sum(p);
    else if (eat(p, ">="))
      value = value >= sum(p);
    else if (eat(p, "<"))
      value = value < sum(p);
    else if (eat(p, ">"))
      value = value > sum(p);
    else
      return value;
  }
}

static long equality(Parse *p)
{
  long value = compare(p);

  for (;;) {
    if (eat(p, "=="))
      value = value == compare(p);
    else if (eat(p, "!="))
      value = value != compare(p);
    else
      return value;
  }
}

static long and_(Parse *p)
{
  long value = equality(p);

  while (eat(p, "&&")) {
    long right = equality(p);
    value = value && right;
  }
  return value;
}

static long or_(Parse *p)
{
  long value = and_(p);

  while (eat(p, "||")) {
    long right = and_(p);
    value = value || right;
  }
  return value;
}

static long ternary(Parse *p)
{
  long condition = or_(p);

  if (!eat(p, "?"))
    return condition;
  long yes = ternary(p);
  if (!eat(p, ":")) {
    p->bad = TRUE;
    return 0;
  }
  long no = ternary(p);
  return condition ? yes : no;
}

long i18n_plural_eval(const char *expression, unsigned long n)
{
  Parse p = { expression, n, FALSE };
  long value = ternary(&p);

  spaces(&p);
  return p.bad || *p.at ? -1 : value;
}

# Translating t-code

t-code is written in English. Each other language is one text file, `po/<language>.po`, in gettext's
format: the English text (`msgid`) and its translation (`msgstr`). Turkish (`po/tr.po`) is there
already. You do not need to know C to add a language or to correct one.

## What you need

- the source: `git clone https://github.com/suacayipkisi/t-code`
- what building needs ([README](../README.md#install)), and gettext (`msgfmt`, `msgmerge`, `msginit`, `xgettext`)
- any text editor, or one made for `.po` files (Poedit, Gtranslator, Lokalize)

## Correcting a translation

Change the `msgstr` in `po/<language>.po`, then build and look at it:

```sh
make
TCODE_DEV=1 build/t-code
```

t-code starts in the desktop's language when it has a translation; Settings (`Ctrl+,`) picks another one, from the
next start on. `make` checks the file too: it
stops at a `%s` that is missing or a quote that is not closed.

## Adding a language

The code is the language's (`de`), with the country only where it matters (`pt_BR`, `zh_CN`).

1. Make the file, here for German:

   ```sh
   make pot
   msginit --no-translator --locale=de --input=po/t-code.pot --output-file=po/de.po
   ```

2. Check its header: `Content-Type` has `charset=UTF-8`, and `Plural-Forms` has your language's rule
   (`msginit` fills it in for the languages it knows).
3. Add a line with the code, `de`, to `po/LINGUAS`.
4. Translate, `make`, and pick the language in Settings.

A text without a translation shows in English, so an unfinished file works: start with what is seen most
(menus, panels, Settings). If Settings lists the code instead of the language's own name, add the name
to the `names` table in `src/application/i18n.c`.

## Writing the texts

- **Keep `%s`, `%d`, `%u` and the like**, each of them, in the same order. When your language needs another order,
  number all of them: `%2$s … %1$s`. `%%` is a percent sign.
- **Keep `\n`** at the start and the end where the English has it, and the spaces at both ends.
- **Keep names as they are:** commands (`npm install -g typescript`), file names, settings' keys, key names (`Ctrl+S`).
- **Counted text** has a `msgstr[0]`, `msgstr[1]`, … for each form in `Plural-Forms`. Fill in all of them.
- **`msgctxt`** tells apart two uses of the same English word ("Files" the menu, "Files" the panel). It is not translated.
- **A command named inside a sentence** ("Restart Language Servers") gets the same words as the command itself has:
  the reader looks for it in the command palette.
- **Keep it short** on buttons, tabs and in the status bar: there is little room.
- The line above an entry (`#: src/git/compare.c:442`) is where the text is used.

Some things stay in English in every language: the log, `settings.ini`'s comments, answers to plugins, and what
other programs say (compilers, git, language servers). GTK's own dialogs, like the file chooser, follow the
system's language, not t-code's.

## Checking

```sh
msgfmt --check --statistics -o /dev/null po/de.po   # mistakes, and how much is left
msgattrib --untranslated po/de.po                   # what is left
build/test-i18n                                     # after make build/test-i18n
```

Then look at it in t-code: a text that is too long, or that reads oddly where it stands, shows only there.

## When the English changes

```sh
make update-po
```

This reads the texts from the source again and brings every `.po` file up to date. Translations are kept; new
texts are empty. A text whose English changed is a new text: its old translation goes to the end of the file, on
lines starting with `#~`.

## In the code

Mark each text a user sees (`src/application/i18n.h` has the details):

| Text | Write |
|---|---|
| In a function | `_("Save")` |
| In a static table or a `#define` | `N_("Save")`, then `_(row->label)` where it is shown |
| One word with two meanings | `C_("menu bar", "Files")` |
| Counted | `i18n_plural("%u file", "%u files", n)` |
| Capitals | `i18n_upper(_("Installed"))` |

- Mark whole sentences, never pieces joined together: other languages order their words differently.
- A marked text without arguments is no format: `g_set_error_literal(…, _("…"))`, or `"%s", _("…")`.
- No `G_GINT64_FORMAT` or other macro inside a marked text: `xgettext` cannot read it.
- Log messages are not marked.

Run `make update-po` in the same change, so the new texts are in the `.po` files.

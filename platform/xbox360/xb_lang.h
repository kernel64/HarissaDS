// HarissaDS - player interface languages (GPL-2.0-only)
//
// The player's own text (games list, menus, Settings, Controls, messages) in eight languages. The English
// text is the key: TR("Settings") returns the current language's text, or the English one when a
// translation is missing. Strings kept in arrays are marked TRN("...") where they are defined (no-op) and
// translated where they are drawn (TR(array[i])). Tables: platform/xbox360/lang/<code>.tsv, compiled into
// xb_lang_data.h by tools/gen_lang.py (which also checks every TR / TRN key of main.cpp and the core's
// labels against each table, format specifiers included).
#ifndef XB_LANG_H
#define XB_LANG_H

enum
{
    XB_LANG_EN, XB_LANG_FR, XB_LANG_DE, XB_LANG_IT, XB_LANG_ES, XB_LANG_PT, XB_LANG_AR, XB_LANG_JA,
    XB_LANG_COUNT
};

#define TRN(s) s

void xb_lang_set(int lang);
int xb_lang_get(void);
// The language's name in its own script ("Français", "العربية", "日本語").
const char *xb_lang_name(int lang);
// Short code ("en", "fr", ... as in the settings file and the .tsv names).
const char *xb_lang_code(int lang);
int xb_lang_from_code(const char *code);   // -1 if unknown
// The console's language (XGetLanguage) as one of ours, English when there is none.
int xb_lang_console(void);
// Right-to-left text (Arabic).
int xb_lang_rtl(void);
const char *TR(const char *en);
// The same in another language (the language list shows each card in its own).
const char *TR_IN(int lang, const char *en);

#endif

// HarissaDS - player interface languages (GPL-2.0-only); see xb_lang.h
#include <xtl.h>
#include <string.h>
#include "xb_lang.h"
#include "xb_lang_data.h"

static int s_lang = XB_LANG_EN;

// (UTF-8 in octal escapes: the XDK compiler reads sources in the system code page)
static const char *const s_name[XB_LANG_COUNT] = {
    "English", "Fran\303\247ais", "Deutsch", "Italiano", "Espa\303\261ol", "Portugu\303\252s",
    "\357\272\215\357\273\237\357\273\214\357\272\256\357\272\221\357\273\264\357\272\224",   // (Arabic in joined forms: the font has those)
    "\346\227\245\346\234\254\350\252\236"
};
static const char *const s_code[XB_LANG_COUNT] = { "en", "fr", "de", "it", "es", "pt", "ar", "ja" };

void xb_lang_set(int lang) { s_lang = lang >= 0 && lang < XB_LANG_COUNT ? lang : XB_LANG_EN; }
int xb_lang_get(void) { return s_lang; }
const char *xb_lang_name(int lang) { return lang >= 0 && lang < XB_LANG_COUNT ? s_name[lang] : ""; }
const char *xb_lang_code(int lang) { return lang >= 0 && lang < XB_LANG_COUNT ? s_code[lang] : "en"; }
int xb_lang_rtl(void) { return s_lang == XB_LANG_AR; }

int xb_lang_from_code(const char *code)
{
    int i;
    for (i = 0; i < XB_LANG_COUNT; i++)
        if (!strcmp(code, s_code[i])) return i;
    return -1;
}

int xb_lang_console(void)
{
    switch (XGetLanguage())
    {
    case XC_LANGUAGE_JAPANESE: return XB_LANG_JA;
    case XC_LANGUAGE_GERMAN: return XB_LANG_DE;
    case XC_LANGUAGE_FRENCH: return XB_LANG_FR;
    case XC_LANGUAGE_SPANISH: return XB_LANG_ES;
    case XC_LANGUAGE_ITALIAN: return XB_LANG_IT;
    case XC_LANGUAGE_PORTUGUESE: return XB_LANG_PT;
    default: return XB_LANG_EN;
    }
}

static unsigned int hash(const char *s)
{
    unsigned int h = 2166136261u;
    while (*s) h = (h ^ (unsigned char)*s++) * 16777619u;
    return h;
}

const char *TR(const char *en) { return TR_IN(s_lang, en); }

const char *TR_IN(int lang, const char *en)
{
    const XbLangEntry *t;
    int lo = 0, hi, n;
    unsigned int h;
    if (!en || lang <= XB_LANG_EN || lang >= XB_LANG_COUNT) return en;
    t = s_langTable[lang];
    n = s_langCount[lang];
    if (!t || !n) return en;
    h = hash(en);
    hi = n - 1;
    while (lo <= hi)
    {
        int mid = (lo + hi) >> 1;
        if (t[mid].hash < h) lo = mid + 1;
        else if (t[mid].hash > h) hi = mid - 1;
        else
        {
            // (equal hashes are next to each other: the key decides)
            int k = mid;
            while (k > 0 && t[k - 1].hash == h) k--;
            for (; k < n && t[k].hash == h; k++)
                if (!strcmp(t[k].en, en)) return t[k].tr;
            return en;
        }
    }
    return en;
}

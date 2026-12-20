#!/usr/bin/env python3
"""Player interface languages: platform/xbox360/lang/strings.tsv -> platform/xbox360/xb_lang_data.h.

Keys are the English strings of the player, as written in the C sources (escapes included):
  TR("..."), TRN("...") and TR_IN(lang, "...") in platform/xbox360/main.cpp and xb_menu.cpp, the screen filter and effect names (core/common/hds_screenfx.cpp),
  the control and action labels (core/common/hds_padmap.cpp) and the save state errors (core/ds/hds_state.cpp).
strings.tsv: a header line (en fr de it es pt ar ja), then one line per key, the columns separated by tabs, all
with C escapes (\\n, \\\\, \\"); '=' in a column means the English text; '#' starts a comment line.
Arabic is turned into its joined presentation forms here (vowel marks dropped), in logical order: the UI
shows lines holding Arabic right to left. Run tools/gen_ui_atlas.py after adding characters (the check below
says which ones the atlas lacks).
Checks, per language: every key translated, no unknown key, the same printf specifiers in the same order,
footer hints ("A:Play|B:Back") keep their buttons. Exit status 1 on an error.

  python tools/gen_lang.py           check + write the header
  python tools/gen_lang.py --keys    print the keys (for a new language)
"""
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
X = os.path.join(ROOT, 'platform', 'xbox360')
LANGS = ['fr', 'de', 'it', 'es', 'pt', 'ar', 'ja']   # (en: the keys themselves; order = xb_lang.h after XB_LANG_EN)
LIT = r'"((?:[^"\\]|\\.)*)"'


def read(p):
    with open(p, encoding='utf-8', errors='replace') as f:
        return f.read()


def array_literals(text, name):
    m = re.search(re.escape(name) + r'[^=]*=\s*\{(.*?)\};', text, re.S)
    if not m:
        sys.exit('gen_lang: array %s not found' % name)
    return re.findall(LIT, m.group(1))


def keys():
    main = read(os.path.join(X, 'main.cpp')) + read(os.path.join(X, 'xb_menu.cpp'))
    k = re.findall(r'\bTR(?:N?|_IN)\((?:\s*\w+\s*,\s*)?' + LIT + r'\)', main)
    scr = read(os.path.join(ROOT, 'core', 'common', 'hds_screenfx.cpp'))
    k += array_literals(scr, 's_filterName')
    k += array_literals(scr, 's_effectName')
    pad = read(os.path.join(ROOT, 'core', 'common', 'hds_padmap.cpp'))
    k += array_literals(pad, 's_srcLabel')
    k += array_literals(pad, 's_actLabel')
    st = read(os.path.join(ROOT, 'core', 'ds', 'hds_state.cpp'))
    m = re.search(r'const char \*hds_state_error\(int code\)(.*?)\n\}', st, re.S)
    k += re.findall(r'return ' + LIT, m.group(1))
    out, seen = [], set()
    for s in k:
        if s not in seen and re.search(r'[A-Za-z]', s):
            seen.add(s)
            out.append(s)
    return out


def unescape(s):
    out = bytearray()
    b = s.encode('utf-8')
    i = 0
    while i < len(b):
        c = b[i]
        if c == 0x5C and i + 1 < len(b):
            n = chr(b[i + 1])
            if n == 'n': out.append(10); i += 2; continue
            if n == 't': out.append(9); i += 2; continue
            if n in '\\"\'': out.append(ord(n)); i += 2; continue
            m = re.match(rb'[0-7]{1,3}', b[i + 1:i + 4])
            if m:
                out.append(int(m.group(0), 8)); i += 1 + len(m.group(0)); continue
        out.append(c)
        i += 1
    return bytes(out)


def c_literal(raw):
    """Bytes -> C literal text: ASCII printable kept, the rest as 3-digit octal."""
    o = []
    for c in raw:
        if c == 10: o.append('\\n')
        elif c == 0x5C: o.append('\\\\')
        elif c == 0x22: o.append('\\"')
        elif 32 <= c < 127: o.append(chr(c))
        else: o.append('\\%03o' % c)
    return '"' + ''.join(o) + '"'


def fnv(b):
    h = 2166136261
    for c in b:
        h = ((h ^ c) * 16777619) & 0xFFFFFFFF
    return h


# ---- Arabic shaping (from HarissaCube's tools/gen_lang.py, same author) ----
# Letter -> (isolated, final, initial, medial) presentation forms; None where
# the letter has no such form (right-joining letters do not join to the next).
FORMS = {
    0x0621: (0xFE80, None, None, None),
    0x0622: (0xFE81, 0xFE82, None, None),
    0x0623: (0xFE83, 0xFE84, None, None),
    0x0624: (0xFE85, 0xFE86, None, None),
    0x0625: (0xFE87, 0xFE88, None, None),
    0x0626: (0xFE89, 0xFE8A, 0xFE8B, 0xFE8C),
    0x0627: (0xFE8D, 0xFE8E, None, None),
    0x0628: (0xFE8F, 0xFE90, 0xFE91, 0xFE92),
    0x0629: (0xFE93, 0xFE94, None, None),
    0x062A: (0xFE95, 0xFE96, 0xFE97, 0xFE98),
    0x062B: (0xFE99, 0xFE9A, 0xFE9B, 0xFE9C),
    0x062C: (0xFE9D, 0xFE9E, 0xFE9F, 0xFEA0),
    0x062D: (0xFEA1, 0xFEA2, 0xFEA3, 0xFEA4),
    0x062E: (0xFEA5, 0xFEA6, 0xFEA7, 0xFEA8),
    0x062F: (0xFEA9, 0xFEAA, None, None),
    0x0630: (0xFEAB, 0xFEAC, None, None),
    0x0631: (0xFEAD, 0xFEAE, None, None),
    0x0632: (0xFEAF, 0xFEB0, None, None),
    0x0633: (0xFEB1, 0xFEB2, 0xFEB3, 0xFEB4),
    0x0634: (0xFEB5, 0xFEB6, 0xFEB7, 0xFEB8),
    0x0635: (0xFEB9, 0xFEBA, 0xFEBB, 0xFEBC),
    0x0636: (0xFEBD, 0xFEBE, 0xFEBF, 0xFEC0),
    0x0637: (0xFEC1, 0xFEC2, 0xFEC3, 0xFEC4),
    0x0638: (0xFEC5, 0xFEC6, 0xFEC7, 0xFEC8),
    0x0639: (0xFEC9, 0xFECA, 0xFECB, 0xFECC),
    0x063A: (0xFECD, 0xFECE, 0xFECF, 0xFED0),
    0x0641: (0xFED1, 0xFED2, 0xFED3, 0xFED4),
    0x0642: (0xFED5, 0xFED6, 0xFED7, 0xFED8),
    0x0643: (0xFED9, 0xFEDA, 0xFEDB, 0xFEDC),
    0x0644: (0xFEDD, 0xFEDE, 0xFEDF, 0xFEE0),
    0x0645: (0xFEE1, 0xFEE2, 0xFEE3, 0xFEE4),
    0x0646: (0xFEE5, 0xFEE6, 0xFEE7, 0xFEE8),
    0x0647: (0xFEE9, 0xFEEA, 0xFEEB, 0xFEEC),
    0x0648: (0xFEED, 0xFEEE, None, None),
    0x0649: (0xFEEF, 0xFEF0, None, None),
    0x064A: (0xFEF1, 0xFEF2, 0xFEF3, 0xFEF4),
}
# Lam followed by one of these alefs: one ligature (isolated, final).
LAM_ALEF = {0x0622: (0xFEF5, 0xFEF6), 0x0623: (0xFEF7, 0xFEF8), 0x0625: (0xFEF9, 0xFEFA), 0x0627: (0xFEFB, 0xFEFC)}


def joins_next(c):
    """The letter connects to the letter after it (dual-joining)."""
    return c in FORMS and FORMS[c][2] is not None


def shape_arabic(text):
    cps = [ord(ch) for ch in text]
    out = []
    i = 0
    while i < len(cps):
        c = cps[i]
        if c not in FORMS:
            out.append(c)
            i += 1
            continue
        prev = cps[i - 1] if i > 0 else None
        joined_before = prev is not None and joins_next(prev)
        if c == 0x0644 and i + 1 < len(cps) and cps[i + 1] in LAM_ALEF:
            out.append(LAM_ALEF[cps[i + 1]][1 if joined_before else 0])
            i += 2
            continue
        nxt = cps[i + 1] if i + 1 < len(cps) else None
        joined_after = joins_next(c) and nxt in FORMS
        iso, fin, ini, med = FORMS[c]
        if joined_before and joined_after:
            f = med
        elif joined_before:
            f = fin
        elif joined_after:
            f = ini
        else:
            f = iso
        out.append(f if f is not None else iso)
        i += 1
    return "".join(chr(c) for c in out)


HARAKAT = re.compile('[\u064B-\u0652\u0670]')   # vowel marks: the UI has no mark placement, MSA UI text goes without


def atlas_codes():
    t = read(os.path.join(X, 'xb_ui_atlas.h'))
    m = re.search(r's_atlasCode\[[^\]]*\]\s*=\s*\{(.*?)\};', t, re.S)
    return set(int(v, 16) for v in re.findall(r'0x([0-9A-Fa-f]+)', m.group(1)))


SPEC = re.compile(r'%(?:%|[-+ #0]*\d*(?:\.\d+)?[hlI]*[a-zA-Z])')


def check_pair(lang, key, tr, errs):
    if SPEC.findall(key) != SPEC.findall(tr):
        errs.append('%s: format specifiers differ: "%s" -> "%s"' % (lang, key, tr))
    if '|' in key and re.match(r'^[A-Z /]+:', key):
        kb = [p.split(':')[0] for p in key.split('|')]
        tb = [p.split(':')[0] for p in tr.split('|')]
        if kb != tb:
            errs.append('%s: footer buttons differ: "%s" -> "%s"' % (lang, key, tr))


_TABLE = None


def load_tsv(lang):
    """The language's column of lang/strings.tsv (header: en fr de it es pt ar ja; '=' = the English text)."""
    global _TABLE
    p = os.path.join(X, 'lang', 'strings.tsv')
    if _TABLE is None:
        _TABLE = {}
        cols = None
        for n, line in enumerate(read(p).split('\n'), 1):
            line = line.rstrip('\r')
            if not line or line.startswith('#'):
                continue
            f = line.split('\t')
            if cols is None:
                cols = f
                continue
            if len(f) != len(cols):
                sys.exit('%s:%d: %d columns, want %d' % (p, n, len(f), len(cols)))
            for c, v in zip(cols[1:], f[1:]):
                d = _TABLE.setdefault(c, {})
                if f[0] in d:
                    sys.exit('%s:%d: key twice: %s' % (p, n, f[0]))
                d[f[0]] = f[0] if v == '=' else v
    return _TABLE.get(lang, {}), p


def main():
    ks = keys()
    if '--keys' in sys.argv:
        for k in ks:
            print(k)
        return 0
    errs, warns = [], []
    out = ['// Generated by tools/gen_lang.py from platform/xbox360/lang/strings.tsv: do not edit.',
           '#ifndef XB_LANG_DATA_H', '#define XB_LANG_DATA_H', '',
           'struct XbLangEntry { unsigned int hash; const char *en; const char *tr; };', '']
    names = []
    atlas = atlas_codes()
    for lang in LANGS:
        d, p = load_tsv(lang)
        rows = []
        for k in ks:
            if k not in d:
                errs.append('%s: missing "%s"' % (lang, k))
                continue
            check_pair(lang, k, d[k], errs)
            kb = unescape(k)
            tr = unescape(d[k]).decode('utf-8')
            if lang == 'ar':
                tr = shape_arabic(HARAKAT.sub('', tr))
            missing = sorted(set(ord(c) for c in tr if ord(c) >= 32 and ord(c) not in atlas))
            if missing:
                errs.append('%s: not in the atlas (run tools/gen_ui_atlas.py): %s in "%s"' % (lang, ' '.join('U+%04X' % c for c in missing), d[k]))
            rows.append((fnv(kb), c_literal(kb), c_literal(tr.encode('utf-8'))))
        for k in d:
            if k not in ks:
                warns.append('%s: unused "%s"' % (lang, k))
        rows.sort()
        name = 's_lang_' + lang
        names.append((name, len(rows)))
        out.append('static const XbLangEntry %s[%d] = {' % (name, max(1, len(rows))))
        for h, en, tr in rows:
            out.append('    { 0x%08Xu, %s, %s },' % (h, en, tr))
        if not rows:
            out.append('    { 0, "", "" },')
        out.append('};')
        out.append('')
    out.append('static const XbLangEntry *const s_langTable[%d] = { 0, %s };' % (len(LANGS) + 1, ', '.join(n for n, c in names)))
    out.append('static const int s_langCount[%d] = { 0, %s };' % (len(LANGS) + 1, ', '.join(str(c) for n, c in names)))
    out.append('')
    out.append('#endif')
    for w in warns:
        print('warning:', w)
    for e in errs:
        print('error:', e)
    with open(os.path.join(X, 'xb_lang_data.h'), 'w', newline='\n', encoding='ascii') as f:
        f.write('\n'.join(out) + '\n')
    print('gen_lang: %d keys, %d errors, %d warnings' % (len(ks), len(errs), len(warns)))
    return 1 if errs else 0


if __name__ == '__main__':
    sys.exit(main())

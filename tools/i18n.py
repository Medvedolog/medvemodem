#!/usr/bin/env python3
"""The LuCI pages' strings (the owner, 2026-10-23: English source, Russian in po/ru).

Each LuCI package keeps po/templates/<domain>.pot and po/<lang>/<domain>.po beside its Makefile. The msgids are the
English literals of _('...') and N_(n, '...', '...') in the package's JavaScript and the titles of its menu.d JSON,
whitespace collapsed as LuCI's _() does before it looks a string up.

    tools/i18n.py scan  [package...]   write the .pot of each package
    tools/i18n.py merge [package...]   bring each .po to its .pot: order, references, new ids empty, old ones dropped
    tools/i18n.py check [package...]   fail on an untranslated, missing or stale id, a placeholder lost, a call that
                                       is not a literal, or a Cyrillic literal outside _() in a converted file

Without a package name, every package listed in PACKAGES.
"""
import json
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
# package dir -> (domain, the JavaScript and JSON it scans)
# the bot's LuCI package needs luci-app-medvemodem and ships with it (one version): its strings live in this catalog,
# since owfeed packs that package without the SDK and its po2lmo; so do the titles of the engine's AT and USSD presets,
# which the modem page translates as it shows them (a glob from the repository root starts with packages/ or profiles/);
# of a modem profile only its hints.title, the name the profile picker shows (an E2E matrix found a phone's Russian
# title on the English page, 2026-12-14)
PACKAGES = {
    'packages/luci-app-medvemodem': ('medvemodem', ['htdocs/**/*.js', 'root/usr/share/luci/menu.d/*.json',
                                                    'packages/luci-app-medvemodem-bot/files/htdocs/**/*.js',
                                                    'packages/luci-app-medvemodem-bot/files/usr/share/luci/menu.d/*.json',
                                                    'profiles/presets/*.json', 'profiles/generic/*.json']),
}
LANGS = {'ru': 'nplurals=3; plural=(n%10==1 && n%100!=11 ? 0 : n%10>=2 && n%10<=4 && (n%100<10 || n%100>=20) ? 1 : 2);'}
# the files whose every user-visible literal is in _() already; the check refuses a Cyrillic literal there
CONVERTED = {
    'packages/luci-app-medvemodem': ['htdocs/luci-static/resources/medvemodem/common.js',
                                     'htdocs/luci-static/resources/view/status/include/60_medvemodem.js',
                                     'htdocs/luci-static/resources/view/medvemodem/dashboard.js',
                                     'htdocs/luci-static/resources/view/medvemodem/settings.js',
                                     'htdocs/luci-static/resources/view/medvemodem/modem.js',
                                     'root/usr/share/luci/menu.d/luci-app-medvemodem.json',
                                     'packages/luci-app-medvemodem-bot/files/htdocs/luci-static/resources/medvemodem/botcommon.js',
                                     'packages/luci-app-medvemodem-bot/files/htdocs/luci-static/resources/view/medvemodem/bot.js',
                                     'packages/luci-app-medvemodem-bot/files/htdocs/luci-static/resources/view/medvemodem/bot-setup.js',
                                     'packages/luci-app-medvemodem-bot/files/htdocs/luci-static/resources/view/medvemodem/bot-settings.js',
                                     'packages/luci-app-medvemodem-bot/files/usr/share/luci/menu.d/luci-app-medvemodem-bot.json',
                                     'profiles/presets/at-presets.json',
                                     'profiles/presets/ussd-codes.json'],
}
CYR = re.compile('[А-Яа-яЁё]')
CTX = '\x01'		# msgctxt and msgid in one key, as LuCI's _(s, c) looks it up
FROM_ROOT = ('packages/', 'profiles/')


def trimws(s):
    return re.sub(r'[ \t\n]+', ' ', s.strip())


def js_string(src, i):
    """the JS string literal at src[i] -> (value, index after it), or None"""
    q = src[i] if i < len(src) else ''
    if q not in '\'"`':
        return None
    out, i = [], i + 1
    while i < len(src):
        c = src[i]
        if c == q:
            return ''.join(out), i + 1
        if q == '`' and c == '$' and src[i + 1:i + 2] == '{':
            return None		# a template with a hole is no fixed id
        if c == '\\':
            n = src[i + 1]
            if n == 'u':
                out.append(chr(int(src[i + 2:i + 6], 16)))
                i += 6
                continue
            out.append({'n': '\n', 't': '\t', 'r': '\r', '0': '\0'}.get(n, n))
            i += 2
            continue
        out.append(c)
        i += 1
    return None


def skip_ws(src, i):
    while i < len(src) and src[i] in ' \t\r\n':
        i += 1
    return i


def skip_arg(src, i):
    """past one argument up to its top-level comma or the closing parenthesis"""
    depth = 0
    while i < len(src):
        c = src[i]
        if c in '\'"`':
            r = js_string(src, i)
            i = r[1] if r else i + 1
            continue
        if c in '([{':
            depth += 1
        elif c in ')]}':
            if not depth:
                return i
            depth -= 1
        elif c == ',' and not depth:
            return i
        i += 1
    return i


def strip_comments(src):
    """the code with its comments and regular expressions blanked (lines kept), strings left alone"""
    out, i, tail = [], 0, ''		# tail: the last code characters, spaces left out
    while i < len(src):
        c = src[i]
        if c in '\'"`':
            r = js_string(src, i)
            end = r[1] if r else i + 1
            out.append(src[i:end])
            tail = (tail + 'q')[-8:]
            i = end
        elif src.startswith('//', i):
            j = src.find('\n', i)
            j = len(src) if j < 0 else j
            out.append(' ' * (j - i))		# blanked, not dropped: offsets stay those of the source
            i = j
        elif src.startswith('/*', i):
            j = src.find('*/', i + 2)
            j = len(src) if j < 0 else j + 2
            out.append(re.sub(r'[^\n]', ' ', src[i:j]))
            i = j
        elif c == '/' and (not tail or tail[-1] in '(,=:!&|?{};[+' or tail.endswith('return')):
            # a regular expression literal: blanked to its end and flags
            j, cls = i + 1, False
            while j < len(src) and src[j] != '\n' and (src[j] != '/' or cls):
                if src[j] == '\\':
                    j += 1
                elif src[j] == '[':
                    cls = True
                elif src[j] == ']':
                    cls = False
                j += 1
            j += 1
            while j < len(src) and src[j].isalpha():
                j += 1
            out.append(' ' * (j - i))
            tail = (tail + 'r')[-8:]
            i = j
        else:
            out.append(c)
            if not c.isspace():
                tail = (tail + c)[-8:]
            i += 1
    return ''.join(out)


def scan_js(path, rel, ids, errors):
    src = strip_comments(path.read_text())
    for m in re.finditer(r'(?<![\w.$])(N_|_)\(', src):
        i = skip_ws(src, m.end())
        line = src.count('\n', 0, m.start()) + 1
        where = f'{rel}:{line}'
        if m.group(1) == 'N_':
            i = skip_ws(src, skip_arg(src, i) + 1)
            one = js_string(src, i)
            if not one:
                errors.append(f'{where}: N_() without a literal singular')
                continue
            i = skip_ws(src, one[1])
            if src[i:i + 1] != ',':
                errors.append(f'{where}: N_() without a plural')
                continue
            many = js_string(src, skip_ws(src, i + 1))
            if not many:
                errors.append(f'{where}: N_() without a literal plural')
                continue
            key = (trimws(one[0]), trimws(many[0]))
        else:
            r = js_string(src, i)
            if not r or src[skip_ws(src, r[1]):][:1] not in (')', ','):
                if src[i:i + 1] == ')' or re.match(r'\s*(s|c)\s*[,)]', src[i:]):
                    continue		# a definition or a pass-through, not a use
                errors.append(f'{where}: _() of something that is not one literal')
                continue
            key = (trimws(r[0]), None)
            # _('OK', 'state'): a context, as LuCI's _(s, c) keys it (c \x01 s), for a word LuCI's own catalog
            # translates otherwise (the base catalog wins a shared id on the router: «OK» showed «Принять»)
            j = skip_ws(src, r[1])
            if src[j:j + 1] == ',':
                c = js_string(src, skip_ws(src, j + 1))
                if not c or src[skip_ws(src, c[1]):][:1] != ')':
                    errors.append(f'{where}: _() with a context that is not one literal')
                    continue
                key = (trimws(c[0]) + CTX + key[0], None)
        if not key[0]:
            errors.append(f'{where}: an empty id')
            continue
        ids.setdefault(key, []).append(where)


def scan_json(path, rel, ids):
    def walk(o):
        if isinstance(o, dict):
            for k, v in o.items():
                if k in ('title', 'name') and isinstance(v, str) and v:
                    ids.setdefault((trimws(v), None), []).append(rel)
                else:
                    walk(v)
        elif isinstance(o, list):
            for v in o:
                walk(v)
    walk(json.loads(path.read_text()))


def scan(pkg):
    domain, globs = PACKAGES[pkg]
    base, ids, errors = ROOT / pkg, {}, []
    for g in globs:
        for p in sorted((ROOT if g.startswith(FROM_ROOT) else base).glob(g)):
            rel = str(p.relative_to(ROOT))
            if p.suffix == '.json' and rel.startswith('profiles/generic/'):
                t = (json.loads(p.read_text()).get('hints') or {}).get('title')
                if isinstance(t, str) and t:
                    ids.setdefault((trimws(t), None), []).append(rel)
            elif p.suffix == '.json':
                scan_json(p, rel, ids)
            else:
                scan_js(p, rel, ids, errors)
    return domain, ids, errors


def cyrillic_literals(pkg):
    """Cyrillic string literals outside _() in the files already converted (comments do not count)"""
    found = []
    for f in CONVERTED.get(pkg, []):
        p = ROOT / f if f.startswith(FROM_ROOT) else ROOT / pkg / f
        if p.suffix == '.json':
            for n, line in enumerate(p.read_text().splitlines(), 1):
                if CYR.search(line):
                    found.append(f'{p.relative_to(ROOT)}:{n}')
            continue
        src = strip_comments(p.read_text())
        i = 0
        while i < len(src):
            if src[i] in '\'"`':
                r = js_string(src, i)
                end = r[1] if r else i + 1
                if r and CYR.search(r[0]):
                    found.append(f'{p.relative_to(ROOT)}:{src.count(chr(10), 0, i) + 1}: {r[0][:50]}')
                i = end
            else:
                i += 1
    return found


def po_quote(s):
    s = s.replace('\\', '\\\\').replace('"', '\\"').replace('\n', '\\n').replace('\t', '\\t')
    return f'"{s}"'


def po_unquote(s):
    s = s.strip()
    assert s.startswith('"') and s.endswith('"'), s
    out, i, body = [], 0, s[1:-1]
    while i < len(body):
        if body[i] == '\\':
            out.append({'n': '\n', 't': '\t', '"': '"', '\\': '\\'}.get(body[i + 1], body[i + 1]))
            i += 2
        else:
            out.append(body[i])
            i += 1
    return ''.join(out)


def read_po(path):
    """{(msgid, msgid_plural): [msgstr...]}, the header apart"""
    entries, header, cur, field = {}, '', None, None

    def flush():
        nonlocal header
        if cur is None:
            return
        if cur['id'] == '':
            header = cur['str'].get(0, '')
        else:
            n = max(cur['str']) + 1 if cur['str'] else 1
            key = cur['id'] if cur.get('ctx') is None else cur['ctx'] + CTX + cur['id']
            entries[(key, cur['plural'])] = [cur['str'].get(k, '') for k in range(n)]
    for line in path.read_text().splitlines() + ['']:
        line = line.strip()
        if not line:
            flush()
            cur, field = None, None
            continue
        if line.startswith('#'):
            continue
        if cur is None:
            cur = {'id': None, 'plural': None, 'str': {}}
        m = re.match(r'(msgctxt|msgid_plural|msgid|msgstr(?:\[(\d+)\])?)\s+(".*")$', line)
        if m:
            kind, val = m.group(1), po_unquote(m.group(3))
            if kind == 'msgctxt':
                cur['ctx'], field = val, ('ctx', None)
            elif kind == 'msgid':
                cur['id'], field = val, ('id', None)
            elif kind == 'msgid_plural':
                cur['plural'], field = val, ('plural', None)
            else:
                k = int(m.group(2) or 0)
                cur['str'][k], field = val, ('str', k)
        elif line.startswith('"') and field:
            val = po_unquote(line)
            if field[0] == 'str':
                cur['str'][field[1]] += val
            else:
                cur[field[0]] += val
    return header, entries


def write_entries(path, header, ids, translations=None, nplurals=2):
    lines = ['msgid ""', 'msgstr ""'] + [po_quote(h + '\n') for h in header] + ['']
    # by file and id, the references without line numbers: an edit elsewhere in a file leaves the catalog alone
    files = {k: sorted(set(r.split(':')[0].split('/', 2)[-1] for r in ids[k])) for k in ids}
    for key in sorted(ids, key=lambda k: (files[k][0], k)):
        lines.append('#: ' + ' '.join(files[key]))
        if CTX in key[0]:
            lines.append('msgctxt ' + po_quote(key[0].split(CTX, 1)[0]))
        lines.append('msgid ' + po_quote(key[0].split(CTX, 1)[-1]))
        old = (translations or {}).get(key)
        if key[1] is not None:
            lines.append('msgid_plural ' + po_quote(key[1]))
            for k in range(nplurals):
                lines.append(f'msgstr[{k}] ' + po_quote(old[k] if old and k < len(old) else ''))
        else:
            lines.append('msgstr ' + po_quote(old[0] if old else ''))
        lines.append('')
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text('\n'.join(lines))


def pot_path(pkg, domain):
    return ROOT / pkg / 'po/templates' / f'{domain}.pot'


def po_path(pkg, domain, lang):
    return ROOT / pkg / 'po' / lang / f'{domain}.po'


def cmd_scan(pkg):
    domain, ids, errors = scan(pkg)
    write_entries(pot_path(pkg, domain), ['Content-Type: text/plain; charset=UTF-8'], ids)
    return errors


def cmd_merge(pkg):
    domain, ids, errors = scan(pkg)
    for lang, forms in LANGS.items():
        p = po_path(pkg, domain, lang)
        _, old = read_po(p) if p.exists() else ('', {})
        gone = [k for k in old if k not in ids]
        for k in gone:
            print(f'{p.relative_to(ROOT)}: dropped {k[0]!r}')
        write_entries(p, ['Content-Type: text/plain; charset=UTF-8', f'Language: {lang}', f'Plural-Forms: {forms}'],
                      ids, old, int(re.search(r'nplurals=(\d+)', forms).group(1)))
    return errors


PLACEHOLDER = re.compile(r'%(?:%|[-+ 0#]*\d*(?:\.\d+)?[sdfixXtmhq])')


def cmd_check(pkg):
    domain, ids, errors = scan(pkg)
    pot = pot_path(pkg, domain)
    if not pot.exists() or set(read_po(pot)[1]) != set(ids):
        errors.append(f'{pot.relative_to(ROOT)}: not current, run tools/i18n.py scan')
    for lang, forms in LANGS.items():
        p = po_path(pkg, domain, lang)
        if not p.exists():
            errors.append(f'{p.relative_to(ROOT)}: missing, run tools/i18n.py merge')
            continue
        header, tr = read_po(p)
        if forms not in header:
            errors.append(f'{p.relative_to(ROOT)}: no Plural-Forms: {forms}')
        n = int(re.search(r'nplurals=(\d+)', forms).group(1))
        for key in ids:
            got = tr.get(key)
            if not got or not all(got) or (key[1] is not None and len(got) != n):
                errors.append(f'{p.relative_to(ROOT)}: no {lang} for {key[0]!r} ({ids[key][0]})')
                continue
            want = sorted(PLACEHOLDER.findall(key[0]))
            for s in got:
                if sorted(PLACEHOLDER.findall(s)) != want:
                    errors.append(f'{p.relative_to(ROOT)}: placeholders differ in {key[0]!r} -> {s!r}')
        for key in tr:
            if key not in ids:
                errors.append(f'{p.relative_to(ROOT)}: stale {key[0]!r}, run tools/i18n.py merge')
    errors += [f'a Cyrillic literal outside _(): {x}' for x in cyrillic_literals(pkg)]
    return errors


def main(argv):
    if not argv or argv[0] not in ('scan', 'merge', 'check'):
        print(__doc__)
        return 2
    pkgs = argv[1:] or list(PACKAGES)
    errors = []
    for pkg in pkgs:
        errors += {'scan': cmd_scan, 'merge': cmd_merge, 'check': cmd_check}[argv[0]](pkg)
    for e in errors:
        print(e)
    return 1 if errors else 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))

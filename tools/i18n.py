#!/usr/bin/env python3
"""Message catalog tools for termica (IP-302).

Messages are the English text wrapped in TR(), TRN() or N_() in src/, plus
the action labels in keys.c (ACTION_NAMES) and any msgid listed in a
catalog's "# @dynamic" block (names that come from data tables such as the
ledger states). Translations live in locales/<language>.po; the built-in
catalogs are generated into src/config/i18n_<language>.c.

    python tools/i18n.py            regenerate locales/termica.pot and the C catalogs
    python tools/i18n.py --check    fail when a catalog is stale, incomplete or unsafe
    python tools/i18n.py --missing es   list the msgids es.po does not translate

A translation must use the same printf conversions as its msgid, in the
same order (termica drops the entry at run time otherwise).
Python 3.8+; run from any directory.
"""

import argparse
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
LOCALES = ROOT / 'locales'
BUILTIN = ['es']

STRING = r'"(?:[^"\\\n]|\\.)*"'
CONCAT = r'(?:' + STRING + r'\s*)+'


def c_unescape(literal_run):
    """Joins adjacent C string literals and decodes their escapes to text."""
    out = bytearray()
    for lit in re.findall(STRING, literal_run):
        body = lit[1:-1]
        i = 0
        while i < len(body):
            c = body[i]
            if c != '\\':
                out += c.encode('utf-8')
                i += 1
                continue
            e = body[i + 1]
            i += 2
            if e == 'n':
                out += b'\n'
            elif e == 't':
                out += b'\t'
            elif e in '"\\\'?':
                out += e.encode()
            elif e == 'x':
                m = re.match(r'[0-9A-Fa-f]{1,2}', body[i:])
                out.append(int(m.group(0), 16))
                i += len(m.group(0))
            elif e in '01234567':
                m = re.match(r'[0-7]{0,2}', body[i:])
                out.append(int(e + m.group(0), 8))
                i += len(m.group(0))
            else:
                raise ValueError('unsupported escape \\' + e + ' in ' + lit)
    return out.decode('utf-8')


def c_escape(text):
    out = []
    for ch in text:
        if ch == '\\':
            out.append('\\\\')
        elif ch == '"':
            out.append('\\"')
        elif ch == '\n':
            out.append('\\n')
        elif ch == '\t':
            out.append('\\t')
        elif ord(ch) < 0x20 or ord(ch) == 0x7F:
            out.append('\\%03o' % ord(ch))
        else:
            out.append(ch)   # the C sources are UTF-8
    return ''.join(out)


def po_escape(text):
    return text.replace('\\', '\\\\').replace('"', '\\"').replace('\n', '\\n').replace('\t', '\\t')


def strip_comments(text):
    # Remove /* */ and // comments without touching string literals.
    out = []
    i = 0
    n = len(text)
    while i < n:
        c = text[i]
        if c == '"':
            m = re.match(STRING, text[i:])
            if not m:
                out.append(c)
                i += 1
                continue
            out.append(m.group(0))
            i += len(m.group(0))
        elif c == "'":
            m = re.match(r"'(?:[^'\\\n]|\\.)*'", text[i:])
            seg = m.group(0) if m else c
            out.append(seg)
            i += len(seg)
        elif text.startswith('/*', i):
            j = text.find('*/', i + 2)
            j = n if j < 0 else j + 2
            out.append(' ' * 1 + '\n' * text.count('\n', i, j))
            i = j
        elif text.startswith('//', i):
            j = text.find('\n', i)
            j = n if j < 0 else j
            i = j
        else:
            out.append(c)
            i += 1
    return ''.join(out)


def extract():
    """Returns {msgid: [locations]} in first-seen order."""
    found = {}

    def add(msgid, where):
        if msgid:
            found.setdefault(msgid, []).append(where)

    for path in sorted((ROOT / 'src').rglob('*.[ch]')):
        rel = path.relative_to(ROOT).as_posix()
        if path.name.startswith('i18n'):
            continue
        text = strip_comments(path.read_text(encoding='utf-8'))
        for m in re.finditer(r'\b(TR|N_)\s*\(\s*(' + CONCAT + r')\s*\)', text):
            add(c_unescape(m.group(2)), rel + ':' + str(text.count('\n', 0, m.start()) + 1))
        for m in re.finditer(r'\bTRN\s*\(', text):
            # TRN(count, "singular", "plural"): the count may contain commas
            # inside parentheses; find the two literal runs after it.
            tail = text[m.end():]
            lm = re.search(r',\s*(' + CONCAT + r')\s*,\s*(' + CONCAT + r')\s*\)', tail)
            if not lm:
                raise ValueError(rel + ': cannot parse TRN at line ' +
                                 str(text.count('\n', 0, m.start()) + 1))
            where = rel + ':' + str(text.count('\n', 0, m.start()) + 1)
            add(c_unescape(lm.group(1)), where)
            add(c_unescape(lm.group(2)), where)
    keys = (ROOT / 'src' / 'config' / 'keys.c').read_text(encoding='utf-8')
    body = re.search(r'ACTION_NAMES\[\]\s*=\s*\{(.*?)\n\};', keys, re.S).group(1)
    for name, label in re.findall(r'\{\s*"([^"]+)",\s*KEY_ACTION_\w+,\s*(' + CONCAT + r')\s*\}', body):
        add(c_unescape(label), 'keys.c:' + name)
    return found


def parse_po(path):
    """Returns (entries {msgid: msgstr}, dynamic set, order list)."""
    entries = {}
    dynamic = set()
    order = []
    in_dynamic = False
    cur_id = cur_str = None
    field = None

    def flush():
        nonlocal cur_id, cur_str, field
        if cur_id is not None and cur_str is not None and cur_id != '':
            if cur_id in entries:
                raise ValueError(str(path) + ': duplicate msgid ' + repr(cur_id))
            entries[cur_id] = cur_str
            order.append(cur_id)
            if in_dynamic:
                dynamic.add(cur_id)
        cur_id = cur_str = None
        field = None

    for raw in path.read_text(encoding='utf-8').splitlines():
        line = raw.strip()
        if line == '# @dynamic':
            flush()
            in_dynamic = True
            continue
        if line == '# @end':
            flush()
            in_dynamic = False
            continue
        if not line or line.startswith('#'):
            continue
        if line.startswith('msgid '):
            flush()
            cur_id = c_unescape(line[6:])
            field = 'id'
        elif line.startswith('msgstr '):
            cur_str = c_unescape(line[7:])
            field = 'str'
        elif line.startswith('"'):
            if field == 'id':
                cur_id += c_unescape(line)
            elif field == 'str':
                cur_str += c_unescape(line)
        else:
            raise ValueError(str(path) + ': cannot read line: ' + raw)
    flush()
    return entries, dynamic, order


CONV = re.compile(r'%(?:%|[-+ #0\']*(?:\*|\d+)?(?:\.(?:\*|\d+))?([hljztL]*)([a-zA-Z]))')


def conversions(text):
    out = []
    for m in re.finditer(r'%(%|[-+ #0\']*(\*|\d+)?(\.(\*|\d+))?([hljztL]*)([a-zA-Z]|$))', text):
        if m.group(1) == '%':
            continue
        stars = ('*' if m.group(2) == '*' else '') + ('*' if m.group(4) == '*' else '')
        out.append(stars + m.group(5) + (m.group(6) or '!'))
    return out


def write_pot(found):
    lines = ['# termica message catalog template (IP-302).',
             '# Generated by tools/i18n.py; copy to <config>/locales/<language>.po to translate.',
             '# Keep every %-conversion of a msgid, in the same order, in its msgstr.', '']
    for msgid, where in found.items():
        # File names only: line numbers would make every edit a stale catalog.
        lines.append('#: ' + ' '.join(sorted({w.split(':')[0] for w in where})[:4]))
        lines.append('msgid "' + po_escape(msgid) + '"')
        lines.append('msgstr ""')
        lines.append('')
    return '\n'.join(lines)


def write_c(language, entries, order):
    out = ['/* Generated by tools/i18n.py from locales/' + language + '.po; do not edit. */',
           '#include "i18n.h"', '',
           'const I18nEntry i18n_catalog_' + language + '[] = {']
    for msgid in order:
        msgstr = entries[msgid]
        if not msgstr:
            continue
        out.append('    { "' + c_escape(msgid) + '",')
        out.append('      "' + c_escape(msgstr) + '" },')
    out.append('};')
    out.append('')
    out.append('const size_t i18n_catalog_' + language + '_count =')
    out.append('    sizeof i18n_catalog_' + language + ' / sizeof i18n_catalog_' + language + '[0];')
    out.append('')
    return '\n'.join(out)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--check', action='store_true', help='fail on a stale or incomplete catalog')
    parser.add_argument('--missing', metavar='LANG', help='list msgids LANG.po does not translate')
    args = parser.parse_args()

    found = extract()
    problems = []
    pot = write_pot(found)
    pot_path = LOCALES / 'termica.pot'

    if args.missing:
        entries, dynamic, _ = parse_po(LOCALES / (args.missing + '.po'))
        for msgid in found:
            if not entries.get(msgid):
                print(repr(msgid))
        return 0

    outputs = {pot_path: pot}
    for language in BUILTIN:
        po = LOCALES / (language + '.po')
        entries, dynamic, order = parse_po(po)
        for msgid in found:
            if not entries.get(msgid):
                problems.append(language + '.po: no translation for ' + repr(msgid) +
                                ' (' + found[msgid][0] + ')')
        for msgid in order:
            if msgid not in found and msgid not in dynamic:
                problems.append(language + '.po: obsolete msgid ' + repr(msgid))
            elif entries[msgid] and conversions(msgid) != conversions(entries[msgid]):
                problems.append(language + '.po: conversions differ for ' + repr(msgid))
            elif any(c.endswith('n') for c in conversions(entries[msgid])):
                problems.append(language + '.po: %n in ' + repr(msgid))
        outputs[ROOT / 'src' / 'config' / ('i18n_' + language + '.c')] = write_c(language, entries, order)

    if args.check:
        for path, text in outputs.items():
            if not path.exists() or path.read_text(encoding='utf-8') != text:
                problems.append(path.relative_to(ROOT).as_posix() + ' is stale; run python tools/i18n.py')
        for p in problems:
            print(p, file=sys.stderr)
        return 1 if problems else 0

    for path, text in outputs.items():
        with path.open('w', encoding='utf-8', newline='\n') as stream:
            stream.write(text)
    for p in problems:
        print(p, file=sys.stderr)
    print('%d messages; %d problems' % (len(found), len(problems)))
    return 1 if problems else 0


if __name__ == '__main__':
    sys.exit(main())

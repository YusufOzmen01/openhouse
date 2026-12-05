#!/usr/bin/env python3
"""Writes the English templates resources/locales/<app>.pot from the TR("..."), TRC("context", "...") and
TRN("one", "many", n) calls in the apps (src/common/i18n.hpp), and brings every resources/locales/<lang>/<app>.po
up to date (new strings added empty, gone ones kept as obsolete, moved ones keep their translation).

One file per app (overlay, installer, dongle-manager, updater); a string used by more than one app, or by
shared code, goes in common.

scripts/i18n-extract.py            (from the repository root; run after changing UI text)
scripts/i18n-extract.py --check    (exit 1 when a template is out of date: for CI)"""
import os
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
SOURCES = ['apps', 'src/common']
SKIP = {'build', 'third_party'}
LOCALES = ROOT / 'resources' / 'locales'

LIT = r'"(?:[^"\\]|\\.)*"'
LITS = rf'{LIT}(?:\s*{LIT})*'   # adjacent literals
CALL = re.compile(rf'\b(TR|TRC|TRN)\s*\(\s*({LITS})(?:\s*,\s*({LITS}))?')


def join(lits):
    """C literal(s) -> the text (escapes kept as in C, which .po uses too)."""
    return ''.join(m[1:-1] for m in re.findall(LIT, lits))


def po_quote(text):
    if '\\n' in text and len(text) > 70:
        parts = re.split(r'(?<=\\n)', text)
        return '""\n' + '\n'.join(f'"{p}"' for p in parts if p)
    return f'"{text}"'


def collect():
    entries = {}   # (ctx, id) -> {plural, refs}
    for base in SOURCES:
        for dirpath, dirs, files in os.walk(ROOT / base):
            dirs[:] = sorted(d for d in dirs if d not in SKIP)
            for f in sorted(files):
                if not f.endswith(('.cpp', '.hpp', '.h')):
                    continue
                path = Path(dirpath) / f
                text = path.read_text(encoding='utf-8', errors='replace')
                for m in CALL.finditer(text):
                    kind, a, b = m.group(1), join(m.group(2)), m.group(3) and join(m.group(3))
                    line = text.count('\n', 0, m.start()) + 1
                    ref = f'{path.relative_to(ROOT).as_posix()}:{line}'
                    if kind == 'TR':
                        key, plural = ('', a), None
                    elif kind == 'TRC':
                        key, plural = (a, b or ''), None
                    else:
                        key, plural = ('', a), b
                    e = entries.setdefault(key, {'plural': plural, 'refs': []})
                    e['refs'].append(ref)
                    if plural:
                        e['plural'] = plural
    return entries


DOMAINS = {'apps/openhouse-overlay/': 'overlay', 'apps/openhouse-installer/': 'installer',
           'apps/doorman-dongle-manager/': 'dongle-manager', 'apps/openhouse-updater/': 'updater'}


def domain_of(entry):
    apps = {next((d for prefix, d in DOMAINS.items() if r.startswith(prefix)), 'common') for r in entry['refs']}
    return apps.pop() if len(apps) == 1 else 'common'


def by_domain(entries):
    out = {d: {} for d in ['common', *DOMAINS.values()]}
    for k, e in entries.items():
        out[domain_of(e)][k] = e
    return out


def order(item):
    file, line = item[1]['refs'][0].rsplit(':', 1)
    return (file, int(line))


def write_pot(entries):
    out = ['msgid ""', 'msgstr ""', '"Content-Type: text/plain; charset=UTF-8\\n"', '']
    for (ctx, msgid), e in sorted(entries.items(), key=order):
        out += [f'#: {r}' for r in e['refs'][:4]]
        if '%' in msgid:
            out.append('#, c-format')
        if ctx:
            out.append(f'msgctxt {po_quote(ctx)}')
        out.append(f'msgid {po_quote(msgid)}')
        if e['plural']:
            out += [f'msgid_plural {po_quote(e["plural"])}', 'msgstr[0] ""', 'msgstr[1] ""']
        else:
            out.append('msgstr ""')
        out.append('')
    return '\n'.join(out)


def parse_po(text):
    """(ctx, id) -> raw entry lines (msgstr part), header text: enough to carry translations over."""
    entries, header = {}, ''
    blocks = re.split(r'\n\s*\n', text.strip())
    for block in blocks:
        # obsolete entries (#~) are read back too, so they stay until a translator drops them
        lines = [l[3:] if l.startswith('#~ ') else l for l in block.split('\n')]
        ctx = msgid = None
        field, buf, values = None, [], {}
        for l in lines:
            m = re.match(r'(msgctxt|msgid_plural|msgid|msgstr(?:\[\d+\])?)\s+(".*")$', l)
            if m:
                if field:
                    values[field] = ''.join(buf)
                field, buf = m.group(1), [m.group(2)[1:-1]]
            elif l.startswith('"') and field:
                buf.append(l[1:-1])
        if field:
            values[field] = ''.join(buf)
        if 'msgid' not in values:
            continue
        if values['msgid'] == '':
            header = block
            continue
        fuzzy = any(l.startswith('#,') and 'fuzzy' in l for l in lines)
        entries[(values.get('msgctxt', ''), values['msgid'])] = (values, fuzzy, [l for l in lines if l.startswith('#.')])
    return entries, header


def update_po(path, entries, known, header, current):
    """known: every translation of this language (from all its files), so a string that moved keeps it."""
    old = parse_po(path.read_text(encoding='utf-8'))[0] if path.exists() else {}
    out = [header, '']
    for (ctx, msgid), e in sorted(entries.items(), key=order):
        values, fuzzy, notes = known.get((ctx, msgid), ({}, False, []))
        out += notes
        out += [f'#: {r}' for r in e['refs'][:4]]
        flags = (['fuzzy'] if fuzzy else []) + (['c-format'] if '%' in msgid else [])
        if flags:
            out.append('#, ' + ', '.join(flags))
        if ctx:
            out.append(f'msgctxt {po_quote(ctx)}')
        out.append(f'msgid {po_quote(msgid)}')
        if e['plural']:
            out.append(f'msgid_plural {po_quote(e["plural"])}')
            forms = sorted(k for k in values if k.startswith('msgstr['))
            n = max(len(forms), 2)
            for i in range(n):
                out.append(f'msgstr[{i}] {po_quote(values.get(f"msgstr[{i}]", ""))}')
        else:
            out.append(f'msgstr {po_quote(values.get("msgstr", ""))}')
        out.append('')
    gone = [k for k in old if k not in current]   # gone from every app (a moved one is in its new file)
    for ctx, msgid in gone:
        values = old[(ctx, msgid)][0]
        if not any(v for k, v in values.items() if k.startswith('msgstr')):
            continue
        if ctx:
            out.append(f'#~ msgctxt "{ctx}"')
        out.append(f'#~ msgid "{msgid}"')
        out.append(f'#~ msgstr "{values.get("msgstr", "")}"')
        out.append('')
    path.write_text('\n'.join(out), encoding='utf-8')
    return len(gone)


def main():
    domains = by_domain(collect())
    if '--check' in sys.argv:
        strip = lambda t: re.sub(r'^#: .*\n', '', t, flags=re.M)
        stale = [d for d, e in domains.items()
                 if strip((LOCALES / f'{d}.pot').read_text(encoding='utf-8') if (LOCALES / f'{d}.pot').exists() else '')
                 != strip(write_pot(e))]
        if stale:
            print('out of date: ' + ', '.join(f'resources/locales/{d}.pot' for d in stale) + ': run scripts/i18n-extract.py')
            return 1
        return 0
    LOCALES.mkdir(parents=True, exist_ok=True)
    for old in LOCALES.glob('*.pot'):
        if old.stem not in domains:
            old.unlink()
    for d, e in domains.items():
        (LOCALES / f'{d}.pot').write_text(write_pot(e), encoding='utf-8')
        print(f'resources/locales/{d}.pot: {len(e)} strings')
    for lang in sorted(p for p in LOCALES.iterdir() if p.is_dir()):
        known, header = {}, ''
        for po in lang.glob('*.po'):
            entries, h = parse_po(po.read_text(encoding='utf-8'))
            header = header or h
            for k, v in entries.items():
                if any(x for f, x in v[0].items() if f.startswith('msgstr')):
                    known[k] = v
        if not header:
            continue
        gone = 0
        current = {k for e in domains.values() for k in e}
        for d, e in domains.items():
            gone += update_po(lang / f'{d}.po', e, known, header, current)
        for po in lang.glob('*.po'):
            if po.stem not in domains:
                po.unlink()
        print(f'resources/locales/{lang.name}: updated')
    return 0

sys.exit(main())

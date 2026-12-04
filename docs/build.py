#!/usr/bin/env python3
"""Builds the x90 documentation data from the Markdown sources.

    python docs/build.py            # parse docs/src, merge the generated forms, write docs/data
    python docs/build.py --forms    # also re-run gen_forms (needs obj/docs/gen_forms.exe: docs/tools/build_tools.ps1)
    python docs/build.py --check    # parse and validate only (non-zero exit on problems)
    python docs/build.py --verify   # also decode every opcode example's bytes and compare them to its text

Sources (the only files to edit):
    docs/src/hooks/NN-category.md     the C++ Hooks guide, one file per category
    docs/src/opcodes/NN-category.md   the x86 / x64 opcode reference, one file per category
    docs/src/pages/NN-name.md         long-form articles (overview, addressing, the hook pipeline...)
    docs/src/conditions.md            the condition-code table

Outputs (generated, committed so GitHub Pages and x90 can fetch them):
    docs/data/hooks.json, opcodes.json, pages.json, manifest.json   fetched by x90 when online
    docs/data/docs.js                                               the same data for the web pages (also works from file://)

Entry format (inside a category file):

    ## Title
    key: value            meta lines right after the heading (keywords, summary, aliases, encodings, flags,
    key: value            example, bytes, zydis, ext, see) until the first blank line

    ### Section           any number of sections; Syntax / Example / Pseudocode bodies are code
    markdown...
"""
import datetime
import hashlib
import json
import os
import re
import subprocess
import sys

ROOT = os.path.dirname(os.path.abspath(__file__))
SRC = os.path.join(ROOT, 'src')
OUT = os.path.join(ROOT, 'data')
REPO = os.path.dirname(ROOT)
GEN_FORMS = os.path.join(REPO, 'obj', 'docs', 'gen_forms.exe')
FORMS_JSON = os.path.join(SRC, 'generated', 'forms.json')
LAYOUTS_JSON = os.path.join(SRC, 'generated', 'layouts.json')
MNEMONICS_TXT = os.path.join(REPO, 'obj', 'docs', 'mnemonics.txt')

CODE_SECTIONS = {'syntax', 'example', 'pseudocode'}
LIST_META = {'see', 'zydis'}

problems = []


def problem(where, msg):
    problems.append(f'{where}: {msg}')


def slug(s):
    s = s.lower().replace('<t>', '-t').replace('c++', 'cpp')
    s = re.sub(r'[^a-z0-9]+', '-', s).strip('-')
    return s or 'x'


def read(path):
    with open(path, encoding='utf-8') as f:
        return f.read().replace('\r\n', '\n')


def front_matter(text, path):
    meta = {}
    if text.startswith('---\n'):
        end = text.find('\n---\n', 4)
        if end < 0:
            problem(path, 'unterminated front matter')
            return meta, text
        for line in text[4:end].split('\n'):
            if ':' in line:
                k, v = line.split(':', 1)
                meta[k.strip()] = v.strip()
        text = text[end + 5:]
    return meta, text


def strip_fence(body):
    """The code inside a section that is a single fenced block (or the raw text when it isn't fenced)."""
    b = body.strip('\n')
    m = re.fullmatch(r'```[\w+-]*\n(.*?)\n?```', b, re.S)
    return (m.group(1) if m else b).rstrip()


def split_entries(text, path):
    """[(title, meta, [(section, body)])] from a category file."""
    entries = []
    cur = None
    section = None
    lines = text.split('\n')
    in_fence = False
    buf = []
    meta_phase = False

    def flush_section():
        nonlocal buf, section
        if cur is not None and section is not None:
            cur[2].append((section, '\n'.join(buf).strip('\n')))
        buf = []

    for ln in lines:
        if ln.startswith('```'):
            in_fence = not in_fence
        if not in_fence and ln.startswith('## ') and not ln.startswith('### '):
            flush_section()
            section = None
            cur = (ln[3:].strip(), {}, [])
            entries.append(cur)
            meta_phase = True
            continue
        if cur is None:
            if ln.strip():
                problem(path, f'text before the first entry: {ln[:60]!r}')
            continue
        if meta_phase:
            if not ln.strip():
                meta_phase = False
                continue
            m = re.match(r'^([a-z][a-z0-9_]*):\s?(.*)$', ln)
            if m and not ln.startswith('### '):
                k, v = m.group(1), m.group(2).strip()
                if k in cur[1]:
                    cur[1][k] += ' ' + v
                else:
                    cur[1][k] = v
                continue
            meta_phase = False
        if not in_fence and ln.startswith('### '):
            flush_section()
            section = ln[4:].strip()
            continue
        if section is None:
            if ln.strip() and not ln.startswith('```'):
                section = 'Details'
            else:
                continue
        buf.append(ln)
    flush_section()
    if in_fence:
        problem(path, 'unterminated ``` fence')
    return entries


def category_files(folder):
    d = os.path.join(SRC, folder)
    return sorted(os.path.join(d, f) for f in os.listdir(d) if f.endswith('.md'))


def build_hooks():
    out, cats, ids = [], [], set()
    for path in category_files('hooks'):
        fm, text = front_matter(read(path), path)
        cat = fm.get('category') or problem(path, 'no category') or 'Misc'
        cats.append({'name': cat, 'blurb': fm.get('blurb', '')})
        for title, meta, sections in split_entries(text, path):
            e = {
                'id': slug(meta.get('id') or title),
                'title': title,
                'category': cat,
                'keywords': meta.get('keywords', ''),
                'summary': meta.get('summary', ''),
                'syntax': '', 'details': '', 'example': '', 'notes': '',
                'sections': [],
                'see': split_see(meta.get('see', '')),
            }
            for name, body in sections:
                low = name.lower()
                if low == 'syntax':
                    e['syntax'] = strip_fence(body)
                elif low == 'example':
                    e['example'] = strip_fence(body)
                elif low == 'details':
                    e['details'] = body.strip()
                elif low == 'notes':
                    e['notes'] = body.strip()
                else:
                    e['sections'].append({'title': name, 'body': body.strip()})
            if not e['summary']:
                problem(path, f'{title}: no summary')
            if e['id'] in ids:
                problem(path, f'{title}: duplicate id {e["id"]}')
            ids.add(e['id'])
            out.append(e)
    return out, cats


def split_see(v):
    """'A, Watch(name, value), B' -> ['A', 'Watch(name, value)', 'B']: commas inside () don't split."""
    out, cur, depth = [], '', 0
    for c in v:
        if c == '(':
            depth += 1
        elif c == ')':
            depth = max(0, depth - 1)
        if c == ',' and depth == 0:
            out.append(cur)
            cur = ''
        else:
            cur += c
    out.append(cur)
    return [x.strip() for x in out if x.strip()]


def default_mnemonics(title):
    """'bt / bts / btr / btc' -> ['bt', 'bts', 'btr', 'btc'];  'movsd (SSE)' -> ['movsd']."""
    t = re.sub(r'\(.*?\)', '', title)
    parts = [p.strip().lower() for p in t.split('/')]
    return [p for p in parts if re.fullmatch(r'[a-z][a-z0-9]*', p)]


def build_opcodes():
    out, cats, ids = [], [], set()
    for path in category_files('opcodes'):
        fm, text = front_matter(read(path), path)
        cat = fm.get('category') or 'Misc'
        topic = fm.get('kind', '') == 'topics'
        cats.append({'name': cat, 'blurb': fm.get('blurb', ''), 'topics': topic})
        for title, meta, sections in split_entries(text, path):
            e = {
                'id': slug(meta.get('id') or title),
                'mnemonic': title,
                'category': cat,
                'topic': topic,
                'aliases': meta.get('aliases', ''),
                'encodings': meta.get('encodings', ''),
                'flags': meta.get('flags', ''),
                'summary': meta.get('summary', ''),
                'example': meta.get('example', ''),
                'exampleBytes': meta.get('bytes', ''),
                'details': '', 'pseudo': '', 'tip': '',
                'sections': [],
                'see': split_see(meta.get('see', '')),
                'zydis': meta.get('zydis', '').split() if 'zydis' in meta else ([] if topic else default_mnemonics(title)),
                'forms': [], 'flagEffects': None,
                'ext': meta.get('ext', '').split(),
            }
            if meta.get('zydis', '') == 'none':
                e['zydis'] = []
            for name, body in sections:
                low = name.lower()
                if low == 'details':
                    e['details'] = body.strip()
                elif low == 'pseudocode':
                    e['pseudo'] = strip_fence(body)
                elif low == 'tip':
                    e['tip'] = body.strip()
                else:
                    e['sections'].append({'title': name, 'body': body.strip()})
            if not e['summary']:
                problem(path, f'{title}: no summary')
            if e['id'] in ids:
                problem(path, f'{title}: duplicate id {e["id"]}')
            ids.add(e['id'])
            out.append(e)
    return out, cats


def build_pages():
    out = []
    d = os.path.join(SRC, 'pages')
    if not os.path.isdir(d):
        return out
    for f in sorted(os.listdir(d)):
        if not f.endswith('.md'):
            continue
        path = os.path.join(d, f)
        fm, text = front_matter(read(path), path)
        m = re.match(r'#\s+(.*)\n', text)
        title = fm.get('title') or (m.group(1).strip() if m else f)
        if m:
            text = text[m.end():]
        out.append({'id': fm.get('id') or slug(re.sub(r'^\d+-', '', f[:-3])), 'title': title,
                    'section': fm.get('section', 'Guide'), 'summary': fm.get('summary', ''), 'body': text.strip()})
    return out


def build_conditions():
    path = os.path.join(SRC, 'conditions.md')
    rows = []
    for ln in read(path).split('\n'):
        m = re.match(r'^\|\s*([0-9A-F])\s*\|(.*)\|\s*$', ln)
        if m:
            cells = [c.strip() for c in m.group(2).split('|')]
            if len(cells) >= 5:
                rows.append({'cc': int(m.group(1), 16), 'name': cells[0], 'aliases': cells[1], 'meaning': cells[2],
                             'test': cells[3], 'kind': cells[4]})
    if len(rows) != 16:
        problem(path, f'expected 16 condition codes, found {len(rows)}')
    return rows


def merge_forms(opcodes, regenerate):
    os.makedirs(os.path.dirname(MNEMONICS_TXT), exist_ok=True)
    with open(MNEMONICS_TXT, 'w', encoding='utf-8') as f:
        for e in opcodes:
            if e['zydis']:
                f.write(e['id'] + '\t' + ' '.join(e['zydis']) + '\n')
    if regenerate:
        if not os.path.exists(GEN_FORMS):
            sys.exit('gen_forms.exe is not built: run docs/tools/build_tools.ps1 first')
        os.makedirs(os.path.dirname(FORMS_JSON), exist_ok=True)
        r = subprocess.run([GEN_FORMS, MNEMONICS_TXT, FORMS_JSON], capture_output=True, text=True)
        print(r.stdout.strip())
        if r.returncode:
            sys.exit(r.stderr)
        for ln in r.stdout.splitlines():
            if ln.startswith('unknown mnemonic'):
                problem('gen_forms', ln)
    if not os.path.exists(FORMS_JSON):
        problem('forms', 'docs/src/generated/forms.json is missing: run with --forms')
        for e in opcodes:
            e.pop('ext', None)
        return
    forms = json.loads(read(FORMS_JSON))
    for e in opcodes:
        g = forms.get(e['id'])
        if not g:
            if e['zydis']:
                problem('forms', f'{e["mnemonic"]}: no generated forms (run with --forms)')
            continue
        e['forms'] = g['forms']
        e['flagEffects'] = g['flags']
        if e['ext']:
            # 'ext: SSE SSE2' keeps only those ISA extensions (movsd the SSE move vs movsd the string op)
            e['forms'] = [f for f in e['forms'] if f['ext'] in e['ext']]
            fe = dict(e['flagEffects'])
            for k in ('tested', 'modified'):
                names = []
                for f in e['forms']:
                    names += [n for n in f[k].split() if n not in names]
                fe[k] = ' '.join(names)
            e['flagEffects'] = fe
        if e['zydis'] and not e['forms']:
            problem('forms', f'{e["mnemonic"]}: the encoder produced no forms for {" ".join(e["zydis"])}')
    for e in opcodes:
        e.pop('ext', None)


ALIASES = {'je': 'jz', 'jne': 'jnz', 'jae': 'jnb', 'jnc': 'jnb', 'jc': 'jb', 'jnae': 'jb', 'ja': 'jnbe', 'jna': 'jbe',
           'jge': 'jnl', 'jnge': 'jl', 'jg': 'jnle', 'jng': 'jle', 'jpe': 'jp', 'jpo': 'jnp',
           'sete': 'setz', 'setne': 'setnz', 'cmove': 'cmovz', 'cmovne': 'cmovnz', 'sal': 'shl',
           'movabs': 'mov', 'rep stosb': 'rep stosb', 'cmovg': 'cmovnle', 'cmovl': 'cmovl', 'cmovge': 'cmovnl',
           'setg': 'setnle', 'setge': 'setnl', 'seta': 'setnbe', 'setae': 'setnb', 'cmova': 'cmovnbe', 'cmovae': 'cmovnb'}


def norm_asm(t):
    """Comparable form of one instruction's text: lower case, no size keywords or spaces, alias mnemonics folded."""
    t = t.lower().split('(')[0].strip()
    t = re.sub(r'\b(byte|word|dword|qword|tbyte|xmmword|ymmword|zmmword|oword|fword)\s+ptr\s*', '', t)
    t = re.sub(r'\b(near|short)\s+', '', t)
    parts = t.split(None, 1)
    if not parts:
        return '', ''
    mn = parts[0]
    if mn in ('rep', 'repe', 'repz', 'repne', 'repnz', 'lock') and len(parts) > 1:
        sub = parts[1].split(None, 1)
        mn = mn + ' ' + sub[0]
        parts = [mn] + sub[1:]
    mn = ALIASES.get(mn, mn)
    ops = parts[1].replace(' ', '') if len(parts) > 1 else ''

    def num(m):
        # Numbers compare by value, whatever their spelling (1, 0x1, 0x01). A whole operand that is a
        # number is an immediate: -1, 0xffffffff and 0xffffffffffffffff are all -1. A number after
        # + - * inside an address keeps its operator (a displacement or scale).
        lead, sign, digits = m.group(1), m.group(2), m.group(3)
        v = int(digits, 16) if digits.startswith('0x') else int(digits)
        if lead in ('', ','):
            if sign == '-':
                v = -v
            if v >= 1 << 63:
                v -= 1 << 64
            elif (1 << 31) <= v < (1 << 32):
                v -= 1 << 32
            return lead + ('-' + hex(-v) if v < 0 else hex(v))
        return lead + sign + hex(v)
    ops = re.sub(r'(^|[,+*\[-])(-?)(0x[0-9a-f]+|\d+)(?![0-9a-z_])', num, ops)
    ops = ops.replace('+0x0]', ']')   # [rip+0x0] == [rip]
    if mn == 'nop':
        ops = ''        # multi-byte nops show their dummy operands differently everywhere
    if mn == 'xchg':
        ops = ','.join(sorted(ops.split(',')))   # xchg is symmetric
    return mn, ops


def verify_examples(opcodes):
    """Decodes every opcode entry's example bytes with Zydis and compares them to the example text."""
    exe = GEN_FORMS
    if not os.path.exists(exe):
        problem('verify', 'gen_forms.exe is not built: run docs/tools/build_tools.ps1')
        return
    todo = {}
    for e in opcodes:
        b = e['exampleBytes']
        if not b or not e['example'] or re.search(r'->|\.\.\.|xx|\?', b):
            continue
        todo[e['id']] = (e['example'], b)
    src = os.path.join(REPO, 'obj', 'docs', 'examples.txt')
    out = os.path.join(REPO, 'obj', 'docs', 'examples.out.txt')
    with open(src, 'w', encoding='utf-8') as f:
        for k, (_, b) in todo.items():
            f.write(f'{k}\t{b}\n')
    subprocess.run([exe, '--decode', src, out], check=True)
    bad = 0
    layouts = {}
    for ln in read(out).split('\n'):
        if '\t' not in ln:
            continue
        k, got, *rest = ln.split('\t')
        if rest and rest[0]:
            layouts[k] = rest[0]
        want = todo[k][0]
        wl = [norm_asm(x) for x in re.split(r'\s*;\s*', want.split('  (')[0]) if x.strip()]
        gl = [norm_asm(x) for x in got.split('; ') if x.strip()]
        ok = len(wl) == len(gl)
        if ok:
            for (wm, wo), (gm, go) in zip(wl, gl):
                if wm != gm:
                    ok = False
                elif wo != go and not re.fullmatch(r'[+-]?(0x)?[0-9a-f]+', wo or 'x'):
                    ok = False   # relative branch targets are written loosely; everything else must match
        if not ok:
            bad += 1
            problem('verify', f'{k}: example "{want}" but its bytes {todo[k][1]} decode as "{got}"')
    print(f'verified {len(todo) - bad} / {len(todo)} opcode examples')
    with open(LAYOUTS_JSON, 'w', encoding='utf-8', newline='\n') as f:
        json.dump(layouts, f, indent=1, sort_keys=True)
        f.write('\n')
    apply_layouts(opcodes)


def apply_layouts(opcodes):
    """Byte roles of each example (one letter per byte: p r v o m s d i), saved by --verify."""
    lay = json.loads(read(LAYOUTS_JSON)) if os.path.exists(LAYOUTS_JSON) else {}
    for e in opcodes:
        e['exampleLayout'] = lay.get(e['id'], '')


def check_links(hooks, opcodes, pages):
    titles = {}
    for kind, items, key in (('hooks', hooks, 'title'), ('opcodes', opcodes, 'mnemonic'), ('pages', pages, 'title')):
        for e in items:
            titles[e[key].lower()] = (kind, e['id'])
            titles[e['id']] = (kind, e['id'])
    def resolve(name):
        return titles.get(name.lower()) or titles.get(slug(name))
    for kind, items, key in (('hooks', hooks, 'title'), ('opcodes', opcodes, 'mnemonic')):
        for e in items:
            fixed = []
            for s in e['see']:
                r = resolve(s)
                if not r:
                    problem(kind, f'{e[key]}: "see" names an unknown entry {s!r}')
                else:
                    fixed.append({'kind': r[0], 'id': r[1], 'title': s})
            e['see'] = fixed
    # [[Title]] links inside Markdown
    def scan(where, text):
        for m in re.finditer(r'\[\[([^\]|]+)(?:\|[^\]]*)?\]\]', text or ''):
            if not resolve(m.group(1)):
                problem(where, f'link to unknown entry [[{m.group(1)}]]')
    for e in hooks:
        for t in [e['details'], e['notes']] + [s['body'] for s in e['sections']]:
            scan('hooks/' + e['title'], t)
    for e in opcodes:
        for t in [e['details'], e['tip']] + [s['body'] for s in e['sections']]:
            scan('opcodes/' + e['mnemonic'], t)
    for p in pages:
        scan('pages/' + p['title'], p['body'])
    return {k: {'kind': v[0], 'id': v[1]} for k, v in titles.items()}


def main():
    args = sys.argv[1:]
    hooks, hook_cats = build_hooks()
    opcodes, op_cats = build_opcodes()
    pages = build_pages()
    conditions = build_conditions()
    if '--check' not in args or '--forms' in args:
        merge_forms(opcodes, '--forms' in args)
    links = check_links(hooks, opcodes, pages)
    if '--verify' in args:
        verify_examples(opcodes)
    else:
        apply_layouts(opcodes)

    content = {
        'hooks': {'categories': hook_cats, 'entries': hooks},
        'opcodes': {'categories': op_cats, 'entries': opcodes, 'conditions': conditions},
        'pages': pages,
    }
    blob = json.dumps(content, ensure_ascii=False, sort_keys=True).encode('utf-8')
    digest = hashlib.sha256(blob).hexdigest()[:16]

    if problems:
        print('\n'.join(problems))
        if '--check' in args:
            sys.exit(1)
    if '--check' in args:
        print(f'ok: {len(hooks)} hook topics, {len(opcodes)} opcode entries, {len(pages)} pages')
        return

    os.makedirs(OUT, exist_ok=True)
    manifest_path = os.path.join(OUT, 'manifest.json')
    old = json.loads(read(manifest_path)) if os.path.exists(manifest_path) else {}
    version = old.get('version', 0)
    if old.get('hash') != digest:
        version += 1
    manifest = {
        'format': 1,
        'version': version,
        'hash': digest,
        'built': old.get('built') if old.get('hash') == digest else datetime.datetime.now(datetime.timezone.utc).strftime('%Y-%m-%d %H:%M UTC'),
        'files': ['hooks.json', 'opcodes.json', 'pages.json'],
        'counts': {'hooks': len(hooks), 'opcodes': len(opcodes), 'forms': sum(len(e['forms']) for e in opcodes), 'pages': len(pages)},
    }

    def write(name, obj):
        with open(os.path.join(OUT, name), 'w', encoding='utf-8', newline='\n') as f:
            json.dump(obj, f, ensure_ascii=False, indent=1)
            f.write('\n')

    hooks_doc = dict(content['hooks'], version=version)
    opcodes_doc = dict(content['opcodes'], version=version)
    write('hooks.json', hooks_doc)
    write('opcodes.json', opcodes_doc)
    write('pages.json', {'version': version, 'pages': pages})
    write('manifest.json', manifest)
    with open(os.path.join(OUT, 'docs.js'), 'w', encoding='utf-8', newline='\n') as f:
        f.write('// Generated by docs/build.py from docs/src. Do not edit.\n')
        f.write('window.X90_DOCS = ')
        json.dump({'manifest': manifest, 'hooks': hooks_doc, 'opcodes': opcodes_doc, 'pages': pages, 'links': links},
                  f, ensure_ascii=False, separators=(',', ':'))
        f.write(';\n')
    print(f'docs v{version}: {len(hooks)} hook topics, {len(opcodes)} opcode entries '
          f'({manifest["counts"]["forms"]} encoded forms), {len(pages)} pages')


if __name__ == '__main__':
    main()

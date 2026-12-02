#!/usr/bin/env python3
"""Turns the parity reports in docs/parity/*.md into LaTeX tables for the manual.

Each report lists vanilla classes under '## Exact', '## Simplified' and '## Missing' as bullet lines shaped like

    - `net.minecraft.block.BlockAnvil` — src/blocks_shapes.c:1200 — full port incl. fall damage.

An indented line under a bullet (a wrapped line, or a sub-bullet of notes) is part of that entry's prose.

Run from the project root:  python tools/gen/parity_to_tex.py
Writes docs/manual/ch/gen-<domain>.tex, one file per report, each defining \\paritytables{<domain>}.
"""
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
PARITY = os.path.join(ROOT, 'docs', 'parity')
OUT = os.path.join(ROOT, 'docs', 'manual', 'ch')

SECTIONS = ('Exact', 'Simplified', 'Missing')
CAPTION = {
    'Exact': 'ported behaviour that matches the Java client',
    'Simplified': 'implemented, but a player, a save file or a server could tell the difference',
    'Missing': 'not implemented',
}


UNICODE = {
    '—': '---', '–': '--', '−': '$-$', '×': r'$\times$', '±': r'$\pm$', '÷': r'$\div$',
    '·': r'$\cdot$', '≤': r'$\le$', '≥': r'$\ge$', '≠': r'$\ne$', '→': r'$\to$',
    '←': r'$\leftarrow$', '°': r'$^\circ$', '≈': r'$\approx$', '…': r'\ldots{}', '½': r'$\frac12$',
    '‘': '`', '’': "'", '“': '``', '”': "''", '§': r'\S{}', '∞': r'$\infty$',
}


def tex_escape(s):
    # An ASCII "--" in a report is literal (Markdown has no dash ligatures; the reports write en dashes as U+2013,
    # mapped below). TeX would join it into an en dash, so split every hyphen pair with an empty group: this holds in
    # any font, whatever the manual's preamble does about typewriter ligatures.
    out = []
    for i, ch in enumerate(s):
        if ch == '\\':
            out.append(r'\textbackslash{}')
        elif ch in '&%$#_{}':
            out.append('\\' + ch)
        elif ch == '~':
            out.append(r'\textasciitilde{}')
        elif ch == '^':
            out.append(r'\textasciicircum{}')
        elif ch == '-' and s[i + 1:i + 2] == '-':
            out.append('-{}')
        elif ord(ch) < 128:
            out.append(ch)
        else:
            out.append(UNICODE.get(ch, '?'))   # anything unmapped would stop pdflatex; flag it visibly instead
    return ''.join(out)


def breakable_tt(s):
    """\\texttt text that may break after '.', '/', '_', ':' and before capitals, so long names fit a column."""
    out = []
    for i, ch in enumerate(s):
        esc = tex_escape(ch)
        if ch.isupper() and i > 0 and s[i - 1].islower():
            out.append(r'\allowbreak{}')
        out.append(esc)
        if ch == '-' and s[i + 1:i + 2] == '-':
            out.append('{}')              # tex_escape sees one character at a time; keep "--" two hyphens here too
        if ch in './_:,':
            out.append(r'\allowbreak{}')
    return r'\texttt{\small %s}' % ''.join(out)


# A command-line option written without backticks ("runs with --script"): set it as the manual's \flag.
BARE_FLAG = re.compile(r'(?<![\w-])(--[a-z][a-z0-9-]*)')


def text_tex(s):
    out = []
    for i, piece in enumerate(BARE_FLAG.split(s)):
        out.append(r'\flag{%s}' % tex_escape(piece) if i % 2 else tex_escape(piece))
    return ''.join(out)


def prose_tex(s):
    """Report prose: `code` spans become breakable typewriter text, "quoted" text gets TeX quotes, the rest is escaped."""
    parts = s.split('`')
    out = []
    for i, part in enumerate(parts):
        if i % 2 == 1 and i < len(parts) - 1:
            out.append(breakable_tt(part).replace(r'\texttt{\small ', r'\texttt{', 1))
        else:
            if i % 2 == 1:
                part = '`' + part          # unbalanced backtick: keep it literal
            part = re.sub(r'"([^"]*)"', '“\\1”', part)   # curly quotes, mapped to `` '' by tex_escape
            out.append(text_tex(part))
    return ''.join(out)


def vanilla_cell(name):
    """Drops the net.minecraft. prefix every vanilla class shares; the chapter already says which package."""
    short = name[len('net.minecraft.'):] if name.startswith('net.minecraft.') else name
    return breakable_tt(short)


def where_cell(where):
    if not where:
        return ''
    if '/' in where or where.endswith(('.c', '.h')) or '.c:' in where or '.h:' in where:
        return breakable_tt(where)
    return tex_escape(where)


def split_entry(line):
    """'- `Class` — src/file.c:12 — prose' -> (class, where, prose); em dash or ' - ' both accepted."""
    body = line.lstrip('-* \t').strip()
    parts = re.split(r'\s+[—–]\s+|\s+--\s+', body, maxsplit=2)
    while len(parts) < 3:
        parts.append('')
    name, where, prose = parts[0], parts[1], parts[2]
    return name.replace('`', ''), where.strip('`'), prose


def parse(path):
    out = {k: [] for k in SECTIONS}
    current = None
    coverage = []
    verified = []
    mode = None
    for raw in open(path, encoding='utf-8'):
        line = raw.rstrip('\n')
        m = re.match(r'^##\s+(\w+)', line)
        if m:
            head = m.group(1)
            current = head if head in SECTIONS else None
            mode = head.lower()
            continue
        if line.startswith('#'):
            continue
        if current and line[:1].isspace() and line.strip() and out[current]:
            # an indented line under an entry - a wrapped line, or a sub-bullet of its notes - belongs to that
            # entry's prose: it is not a vanilla class of its own, and counting it as one inflated the totals
            name, where, prose = out[current][-1]
            out[current][-1] = (name, where, prose + ' ' + re.sub(r'^[-*]\s+', '', line.strip()))
        elif current and line.strip().startswith(('-', '*')):
            out[current].append(split_entry(line))
        elif mode == 'coverage' and line.strip():
            coverage.append(line.strip())
        elif mode == 'verified' and line.strip():
            verified.append(line.strip())
    return out, ' '.join(coverage), ' '.join(verified)


def emit(domain, entries, coverage, verified):
    lines = ['%% generated by tools/gen/parity_to_tex.py from docs/parity/%s.md -- do not edit' % domain, '']
    if coverage:
        lines += [prose_tex(coverage), '']
    for sec in SECTIONS:
        rows = entries[sec]
        lines.append(r'\section*{%s}' % sec)
        lines.append(r'\addcontentsline{toc}{section}{%s}' % sec)
        lines.append('%s: %d entries.' % (CAPTION[sec].capitalize(), len(rows)))
        if not rows:
            lines += ['', 'None.', '']
            continue
        lines += ['', r'\begin{longtable}{@{}>{\raggedright\arraybackslash}p{0.27\linewidth}'
                      r'>{\raggedright\arraybackslash}p{0.23\linewidth}>{\raggedright\arraybackslash}p{0.44\linewidth}@{}}',
                  r'\toprule', r'\textbf{Vanilla} & \textbf{Here} & \textbf{Notes} \\', r'\midrule', r'\endhead']
        for name, where, prose in rows:
            lines.append('%s & %s & %s \\\\' % (vanilla_cell(name), where_cell(where), prose_tex(prose)))
        lines += [r'\bottomrule', r'\end{longtable}', '']
    if verified:
        lines += [r'\section*{Verified by}', r'\addcontentsline{toc}{section}{Verified by}', prose_tex(verified), '']
    open(os.path.join(OUT, 'gen-%s.tex' % domain), 'w', encoding='utf-8', newline='\n').write('\n'.join(lines) + '\n')
    return {s: len(entries[s]) for s in SECTIONS}


DOMAIN_TITLES = {
    'blocks': 'Blocks and tile entities', 'items': 'Items, recipes and loot', 'entities': 'Entities',
    'worldgen': 'World generation', 'rendering': 'Rendering', 'sound': 'Sound', 'gui': 'User interface',
    'commands': 'Commands', 'network': 'Multiplayer and save formats', 'ultrafps': 'UltraFPS mode',
    'modding': 'The Lua modding API, against Forge',
}

# reports of a mode rather than of vanilla's systems: their own tables (gen-<name>.tex) are made, but their entries
# are deviations the mode is allowed (docs/DESIGN.md), not parity gaps, so the summary and its totals leave them out
MODES = {'ultrafps'}
# reports measured against Forge rather than vanilla (docs/parity/modding.md: the Lua API's coverage of Forge 1.12.2):
# their tables are made like any other (ch. 19 inputs gen-modding.tex), but they are no difference from vanilla, so the
# summary of differences leaves them out as it leaves the modes out
NOT_VANILLA = MODES | {'modding'}


def emit_summary(all_entries):
    """gen-summary.tex: counts per domain, then every Simplified and Missing entry grouped by domain."""
    lines = ['%% generated by tools/gen/parity_to_tex.py -- do not edit', '',
             r'\begin{longtable}{@{}lrrr@{}}', r'\toprule',
             r'\textbf{System} & \textbf{Exact} & \textbf{Simplified} & \textbf{Missing} \\', r'\midrule', r'\endhead']
    tot = [0, 0, 0]
    for domain, entries in all_entries:
        c = [len(entries[s]) for s in SECTIONS]
        tot = [a + b for a, b in zip(tot, c)]
        lines.append('%s & %d & %d & %d \\\\' % (tex_escape(DOMAIN_TITLES.get(domain, domain)), c[0], c[1], c[2]))
    lines += [r'\midrule', r'\textbf{Total} & %d & %d & %d \\' % tuple(tot), r'\bottomrule', r'\end{longtable}', '']
    for kind in ('Simplified', 'Missing'):
        lines += [r'\section{%s, by system}' % kind, '']
        for domain, entries in all_entries:
            rows = entries[kind]
            if not rows:
                continue
            lines += [r'\subsection*{%s}' % tex_escape(DOMAIN_TITLES.get(domain, domain)),
                      r'\begin{itemize}[nosep,leftmargin=1.2em]']
            for name, where, prose in rows:
                lines.append(r'\item \texttt{\small %s}: %s' % (tex_escape(name), prose_tex(prose)))
            lines += [r'\end{itemize}', '']
    open(os.path.join(OUT, 'gen-summary.tex'), 'w', encoding='utf-8', newline='\n').write('\n'.join(lines) + '\n')


def main():
    if not os.path.isdir(PARITY):
        sys.exit('no docs/parity directory')
    os.makedirs(OUT, exist_ok=True)
    total = {s: 0 for s in SECTIONS}
    all_entries = []
    for fn in sorted(os.listdir(PARITY)):
        if not fn.endswith('.md') or fn == 'README.md':
            continue
        domain = fn[:-3]
        entries, coverage, verified = parse(os.path.join(PARITY, fn))
        counts = emit(domain, entries, coverage, verified)
        if domain not in NOT_VANILLA:
            all_entries.append((domain, entries))
            for s in SECTIONS:
                total[s] += counts[s]
        print('%-12s exact %4d  simplified %4d  missing %4d' % (domain, counts['Exact'], counts['Simplified'], counts['Missing']))
    emit_summary(all_entries)
    print('%-12s exact %4d  simplified %4d  missing %4d' % ('TOTAL', total['Exact'], total['Simplified'], total['Missing']))


if __name__ == '__main__':
    main()

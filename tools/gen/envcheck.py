#!/usr/bin/env python3
# envcheck.py - fail when a hidden setting the sources read is not documented ("make envcheck").
#
#   python3 tools/gen/envcheck.py [ROOT]
#
# It extracts, from the sources themselves:
#
#   - every environment variable: getenv("X") in src/ (src/forge and src/tls included) and tests/, a call with a
#     string literal of any C helper whose body hands its own name argument to getenv (env_on, env_has, ...),
#     System.getenv("X") in java/src, java/full and tests/oracle, and ${X:-...} in tests/*.sh, tools/deps/*.sh and
#     tools/unixcheck/*.sh (the scripts at the top of those directories, not the libraries' own under
#     tools/deps/src) where the script has not assigned X itself first;
#   - every command-line option: the --help table and the argv tests of src/game.c and src/server_main.c;
#   - every --script operation (and the screens "open" knows) in src/game.c;
#   - every GL path name, glx_register("name", ...) in src/;
#   - every Java system property the Forge layer reads (System.getProperty, Boolean.getBoolean, Integer.getInteger,
#     Long.getLong in java/src and java/full), less the JVM's own (java., os., file., line., user., path., sun.);
#   - every macro the Makefile uses that is meant to be set by hand, and every environment variable its recipes
#     and tools/gen/*.sh read.
#
# and checks that docs/slopcraft.6 names each of the first five (the operations inside its "Script operations"
# subsection, the GL paths inside "GL paths"), that docs/manual/ch/03-running.tex names every environment variable,
# operation and GL path too, and that the Makefile's header comment names each of the last. It also fails on an
# SC_ name either document mentions that the sources neither read nor use as a preprocessor macro, unless it is in
# REMOVED below. Exit status 0 when everything is documented, 1 with the list of what is not.
#
# Python 3 and its standard library only.
import os
import re
import sys

ROOT = os.path.abspath(sys.argv[1] if len(sys.argv) > 1 else os.path.join(os.path.dirname(__file__), '..', '..'))

# SC_ names the documents may mention although nothing reads them any more: they say so.
REMOVED = {'SC_SPANBULK'}
# Makefile macros that are the Makefile's own plumbing, not settings.
MAKE_INTERNAL = {'OBJS', 'HDRS', 'FIRST_OBJS', 'JOBS', 'REQUIRE', 'FORGE_PROBE', 'MODE', 'FRONTEND', 'MAKE',
                 'TTY_MODE', 'TTY_HFLAGS'}
# Variables of the system or of make itself that a recipe or a script reads in passing.
SYSTEM_VARS = {'PATH', 'PWD', 'HOME', 'IFS', 'MAKEFLAGS', 'NUMBER_OF_PROCESSORS', 'MAKE', 'CDPATH', 'NF', 'OLDPWD'}
JVM_PROPERTY = re.compile(r'^(java|os|file|line|user|path|sun|jdk)\.')


def read(rel):
    with open(os.path.join(ROOT, rel), encoding='utf-8', errors='replace') as f:
        return f.read()


def files_under(rel, exts):
    out = []
    base = os.path.join(ROOT, rel)
    for dp, dn, fn in os.walk(base):
        dn.sort()
        for f in sorted(fn):
            if f.endswith(exts):
                out.append(os.path.relpath(os.path.join(dp, f), ROOT).replace(os.sep, '/'))
    return out


def files_in(rel, exts):
    base = os.path.join(ROOT, rel)
    return [rel + '/' + f for f in sorted(os.listdir(base)) if f.endswith(exts) and os.path.isfile(os.path.join(base, f))]


def add(found, name, where):
    found.setdefault(name, set()).add(where)


# ---------------------------------------------------------------- the sources

def c_env_vars(found, rels):
    helper_def = re.compile(r'\b(\w+)\s*\(\s*const\s+char\s*\*\s*(\w+)\s*(?:,[^)]*)?\)\s*\{(.{0,400}?)\}', re.S)
    texts = {rel: read(rel) for rel in rels}
    helpers = {'getenv'}
    for text in texts.values():
        for m in helper_def.finditer(text):
            if re.search(r'\bgetenv\s*\(\s*' + re.escape(m.group(2)) + r'\s*\)', m.group(3)):
                helpers.add(m.group(1))
    call = re.compile(r'\b(' + '|'.join(sorted(helpers)) + r')\s*\(\s*"([A-Za-z_][A-Za-z0-9_]*)"')
    for rel, text in texts.items():
        for m in call.finditer(text):
            add(found, m.group(2), rel)


def java_env_vars(found, rels):
    for rel in rels:
        for m in re.finditer(r'System\.getenv\s*\(\s*"([A-Za-z_][A-Za-z0-9_]*)"', read(rel)):
            add(found, m.group(1), rel)


def shell_env_vars(found, rels):
    for rel in rels:
        text = re.sub(r'(?m)(^|\s)#.*$', r'\1', read(rel))   # comments: "CC=..." in an example is no assignment
        for m in re.finditer(r'\$\{([A-Z][A-Z0-9_]*):?[-=+]', text):
            name = m.group(1)
            if name in SYSTEM_VARS:
                continue
            # assigned by the script before this read, other than as NAME=${NAME:-...}: its own variable
            own = [a for a in re.finditer(r'(?:^|[;&|\s])' + name + r'=([^\s;]*)', text)
                   if a.start() < m.start() and not a.group(1).startswith('${' + name)]
            if not own:
                add(found, name, rel)


def java_properties(found, rels):
    pat = re.compile(r'(?:System\.getProperty|Boolean\.getBoolean|Integer\.getInteger|Long\.getLong)\s*\(\s*"([^"]+)"')
    for rel in rels:
        for m in pat.finditer(read(rel)):
            if not JVM_PROPERTY.match(m.group(1)):
                add(found, m.group(1), rel)


def options(found):
    game = read('src/game.c')
    for m in re.finditer(r'\{\s*"(--[a-z0-9-]+)",\s*(?:NULL|"(-[A-Za-z])")', game):
        add(found, m.group(1), 'src/game.c (--help)')
        if m.group(2):
            add(found, m.group(2), 'src/game.c (--help)')
    for rel in ('src/game.c', 'src/server_main.c'):
        for m in re.finditer(r'strcmp\(\s*argv\[i\]\s*,\s*"([^"]+)"\s*\)', read(rel)):
            add(found, m.group(1), rel)


def script_ops(found, screens):
    game = read('src/game.c')
    for m in re.finditer(r'strcmp\(\s*l->op\s*,\s*"([a-z0-9]+)"\s*\)', game):
        add(found, m.group(1), 'src/game.c')
    for m in re.finditer(r'strcmp\(\s*what\s*,\s*"([a-z0-9]+)"\s*\)', game):
        add(screens, m.group(1), 'src/game.c (open)')


def gl_paths(found, rels):
    for rel in rels:
        for m in re.finditer(r'\bglx_register\s*\(\s*"([a-z0-9]+)"', read(rel)):
            add(found, m.group(1), rel)


def make_settings(found):
    mk = read('Makefile')
    for name in sorted(set(re.findall(r'\$\(([A-Z][A-Z0-9_]*)\)', mk))):
        if name not in MAKE_INTERNAL:
            add(found, name, 'Makefile')
    assigned_in_recipes = set(re.findall(r'(?:^|[\s;(])([A-Z][A-Z0-9_]*)=', mk))
    for name in set(re.findall(r'\$\$\{?([A-Z][A-Z0-9_]*)', mk)):
        if name not in SYSTEM_VARS and name not in assigned_in_recipes:
            add(found, name, 'Makefile (recipe)')
    for rel in files_under('tools/gen', ('.sh',)):
        text = read(rel)
        own = set(re.findall(r'(?:^|[\s;(])([A-Z][A-Z0-9_]*)=', text))
        for name in set(re.findall(r'\$\{?([A-Z][A-Z0-9_]*)', text)):
            if name not in SYSTEM_VARS and name not in own:
                add(found, name, rel)


def preprocessor_macros():
    names = set()
    for rel in files_under('src', ('.c', '.h', '.inc', '.m')) + files_under('tests', ('.c', '.h')):
        names.update(re.findall(r'#\s*(?:if|ifdef|ifndef|elif|define)\b[^\n]*?\b(SC_[A-Z0-9_]+)', read(rel)))
    for rel in ['Makefile'] + files_under('tools/gen', ('.sh',)):
        names.update(re.findall(r'-D(SC_[A-Z0-9_]+)', read(rel)))
    return names


# ---------------------------------------------------------------- the documents

def man_text():
    t = read('docs/slopcraft.6')
    t = re.sub(r'\\f[BIRP]', '', t)
    t = t.replace('\\-', '-').replace('\\&', '').replace('\\(em', ' ')
    return t


def tex_text(rel):
    t = read(rel)
    t = t.replace('\\allowbreak{}', '').replace('\\_', '_').replace('\\-', '').replace('\\textasciitilde', '~')
    return t


def region(text, start, end_pat):
    i = text.find(start)
    if i < 0:
        return ''
    m = re.compile(end_pat, re.M).search(text, i + len(start))
    return text[i:m.start() if m else len(text)]


def mentions(text, name):
    return re.search(r'(?<![\w.-])' + re.escape(name) + r'(?![\w-])', text) is not None


def main():
    env, props, opts, ops, screens, glp, mk = {}, {}, {}, {}, {}, {}, {}
    c_env_vars(env, files_under('src', ('.c', '.h', '.inc', '.m')) + files_under('tests', ('.c', '.h')))
    java_env_vars(env, files_under('java/src', ('.java',)) + files_under('java/full', ('.java',)) +
                  files_under('tests', ('.java',)))
    shell_env_vars(env, files_in('tests', ('.sh',)) + files_in('tools/deps', ('.sh',)) +
                   files_in('tools/unixcheck', ('.sh',)))
    java_properties(props, files_under('java/src', ('.java',)) + files_under('java/full', ('.java',)))
    options(opts)
    script_ops(ops, screens)
    gl_paths(glp, files_under('src', ('.c', '.h', '.inc')))
    make_settings(mk)

    man = man_text()
    run = tex_text('docs/manual/ch/03-running.tex')
    mk_header = re.match(r'(?:#[^\n]*\n|\n)*', read('Makefile')).group(0)
    man_ops = region(man, '.SS Script operations', r'^\.S[HS] ')
    man_gl = region(man, '.SS GL paths', r'^\.S[HS] ')
    run_ops = region(run, '\\section{The scripting harness}', r'^\\section\{')
    run_gl = region(run, '\\label{sec:glpaths}', r'^\\(?:sub)?section\{')

    missing = []

    def need(kind, found, text, doc):
        for name in sorted(found):
            if not mentions(text, name):
                missing.append('%s %s (read in %s) is not in %s' % (kind, name, ', '.join(sorted(found[name])), doc))

    need('environment variable', env, man, 'docs/slopcraft.6')
    need('environment variable', env, run, 'docs/manual/ch/03-running.tex')
    need('Java system property', props, man, 'docs/slopcraft.6')
    need('option', opts, man, 'docs/slopcraft.6')
    need('script operation', ops, man_ops, 'docs/slopcraft.6 (Script operations)')
    need('script operation', ops, run_ops, 'docs/manual/ch/03-running.tex (The scripting harness)')
    need('screen of "open"', screens, man_ops, 'docs/slopcraft.6 (Script operations)')
    need('screen of "open"', screens, run_ops, 'docs/manual/ch/03-running.tex (The scripting harness)')
    need('GL path', glp, man_gl, 'docs/slopcraft.6 (GL paths)')
    need('GL path', glp, run_gl, 'docs/manual/ch/03-running.tex (GL paths)')
    need('make setting', mk, mk_header, "the Makefile's header comment")

    known = set(env) | preprocessor_macros() | REMOVED
    for doc, text in (('docs/slopcraft.6', man), ('docs/manual/ch/03-running.tex', run)):
        for name in sorted(set(re.findall(r'(?<![\w-])(SC_[A-Z0-9_]*[A-Z0-9])(?![\w-])', text))):
            if name not in known:
                missing.append('%s names %s, which nothing in the sources reads (stale? or add it to REMOVED)'
                               % (doc, name))

    if missing:
        for line in missing:
            print('envcheck: ' + line, file=sys.stderr)
        print('envcheck: %d problem(s)' % len(missing), file=sys.stderr)
        return 1
    print('envcheck: %d environment variables, %d Java properties, %d options, %d script operations '
          '(%d screens), %d GL paths and %d make settings, all documented'
          % (len(env), len(props), len(opts), len(ops), len(screens), len(glp), len(mk)))
    return 0


if __name__ == '__main__':
    sys.exit(main())

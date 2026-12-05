"""Shared by mkwt.py, mergewt.py and rmwt.py: where the main tree and the agent worktrees are, and link handling."""
import os
import stat
import subprocess
import sys

# The big untracked directories an agent's tree borrows from the main tree instead of copying: the game files and the
# prebuilt dependencies. They are LINKED (a junction on Windows, a symlink elsewhere), so a worktree must never be
# deleted with rm -rf: that would follow the links into the main tree's own files. rmwt.py removes the links first.
LINKS = ['assets', 'libraries', 'resources', 'build/deps']
LINK_PARENTS = ['tools', 'tools/deps']   # every directory in these that the checkout lacks is linked too
# Small build inputs the suites read, copied so an agent's build cannot overwrite the main tree's
COPIES = ['build/testgame', 'build/testmods', 'build/forge', 'build/vanilla-worlds', 'build/.fastlibs',
          'build/slopcraft-forge.jar', 'build/slopcraft-forge.classpath', 'build/java/vanilla-resources.jar',
          'build/java/asm-extras.jar']


def run(*args, cwd, input=None, check=True):
    r = subprocess.run(args, cwd=cwd, input=input, capture_output=True)
    if check and r.returncode != 0:
        sys.exit('FAILED %s in %s:\n%s%s' % (' '.join(args), cwd, r.stdout.decode(errors='replace'),
                                             r.stderr.decode(errors='replace')))
    return r


def main_tree():
    """The main checkout, also when called from inside a worktree: the parent of the common .git directory."""
    here = os.path.dirname(os.path.abspath(__file__))
    out = run('git', 'rev-parse', '--path-format=absolute', '--git-common-dir', cwd=here).stdout.decode().strip()
    return os.path.dirname(out).replace('\\', '/')


def wt_root(main):
    """Where the worktrees go: $SC_WT, or <main>-wt beside the main tree."""
    return (os.environ.get('SC_WT') or main.rstrip('/') + '-wt').replace('\\', '/')


def is_link(path):
    """A symlink or a Windows junction (any reparse point)."""
    try:
        st = os.lstat(path)
    except OSError:
        return False
    if stat.S_ISLNK(st.st_mode):
        return True
    return bool(getattr(st, 'st_file_attributes', 0) & 0x400)   # FILE_ATTRIBUTE_REPARSE_POINT


def make_link(src, link):
    if os.name == 'nt':
        subprocess.run(['cmd', '/c', 'mklink', '/J', link.replace('/', '\\'), src.replace('/', '\\')],
                       capture_output=True, check=True)
    else:
        os.symlink(src, link, target_is_directory=True)


def remove_link(path):
    """Remove the link itself, never what it points at."""
    if os.name == 'nt':
        os.rmdir(path)      # on a junction this removes the reparse point only
    else:
        os.unlink(path)

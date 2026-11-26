#!/bin/sh
# curses.sh CC_AND_FLAGS LOCAL_LDFLAGS - "make tty"'s curses probe. Prints "CFLAGS;LIBS" for a wide-character
# curses that compiles and links with this compiler and these flags - src/tty_curses.c draws U+2580 with
# setcchar/wadd_wch, so a curses without the wide-character functions will not do - and nothing at all on Windows
# (whose terminal front end writes escape sequences itself) or with TTY_CURSES=no. A Unix with none stops the build
# with a message saying what to install.
#
# The probe is a real compile and link of the calls the front end makes, as the Makefile's REQUIRE does for the
# required libraries, against each of these in turn - the first that works wins:
#
#   pkg-config ncursesw         its -I flags (not its -D ones: a feature-test macro from a .pc file would apply to
#                               the whole tree) and its link flags. Linux, and a BSD with pkgconf.
#   PREFIX/include/ncursesw     with -lncursesw from PREFIX/lib, for PREFIX /usr/pkg and /usr/local: pkgsrc's
#                               ncurses on NetBSD, a ports one elsewhere. Header and library from the same place,
#                               since a curses.h of one curses with the library of another links and then fails.
#   -lncursesw                  the system's own: glibc distributions, FreeBSD, and OpenBSD (where libncursesw is
#                               another name for base libcurses, ncurses 5.7 built wide)
#   -lncursesw -ltinfo          a distribution that splits the terminfo half out and has no linker script for it
#   -lcurses, -lcurses -lterminfo, -lncurses
#                               the remaining spellings: OpenBSD again, NetBSD's own X/Open curses, a wide-only
#                               ncurses installed as libncurses
#
# Messages go to stderr; stdout carries only the answer.
cc=$1
loc_lb=$2
case `uname -s 2>/dev/null` in
MINGW*|MSYS*|CYGWIN*|Windows_NT) exit 0 ;;
esac
case "$TTY_CURSES" in
no)	echo "make: terminal front end: TTY_CURSES=no - escape sequences written by hand, no curses" >&2
	exit 0 ;;
''|yes) ;;
*)	echo "make: TTY_CURSES=$TTY_CURSES is not one of yes, no" >&2
	exit 1 ;;
esac

mkdir -p build
src=build/.curses.c
bin=build/.curses
cat > "$src" << 'EOF'
#define NCURSES_WIDECHAR 1
#define _XOPEN_SOURCE_EXTENDED 1
#include <stdio.h>
#include <curses.h>
#include <term.h>
int main(void) {
	static const wchar_t half[2] = { 0x2580, 0 };
	cchar_t c;
	int err = 0;
	if (setupterm((char *)"xterm", 1, &err) != OK) return 1;
	if (!newterm((char *)"xterm", stdout, stdin)) return 1;
	setcchar(&c, half, WA_NORMAL, 0, NULL);
	mvwadd_wch(stdscr, 0, 0, &c);
	keypad(stdscr, TRUE);
	if (wgetch(stdscr) == ERR && tigetnum((char *)"colors") < 0) return 1;
	return endwin() == OK ? 0 : 1;
}
EOF

try() {        # try CFLAGS LIBS: compile and link the probe
	rm -f "$bin" "$bin.exe"
	$cc $1 "$src" -o "$bin" $loc_lb $2 > /dev/null 2>&1
}

answer=''
pc=''
for c in pkg-config pkgconf; do
	command -v $c > /dev/null 2>&1 && { pc=$c; break; }
done
if [ -n "$pc" ] && $pc --exists ncursesw 2>/dev/null; then
	cf=''
	for f in `$pc --cflags ncursesw 2>/dev/null`; do
		case $f in -I*) cf="$cf $f" ;; esac
	done
	lb=`$pc --libs ncursesw 2>/dev/null`
	try "$cf" "$lb" && answer="$cf;$lb"
fi
if [ -z "$answer" ]; then
	for p in /usr/pkg /usr/local; do
		[ -f $p/include/ncursesw/curses.h ] || continue
		try "-I$p/include/ncursesw" "-L$p/lib -lncursesw" && { answer="-I$p/include/ncursesw;-L$p/lib -lncursesw"; break; }
	done
fi
if [ -z "$answer" ]; then
	for lb in '-lncursesw' '-lncursesw -ltinfo' '-lcurses' '-lcurses -lterminfo' '-lncurses'; do
		try '' "$lb" && { answer=";$lb"; break; }
	done
fi
rm -f "$src" "$bin" "$bin.exe"

if [ -z "$answer" ]; then
	echo "make: the terminal front end draws through curses, and no wide-character curses compiles and links here." >&2
	echo "  Install one: apt install libncurses-dev (Debian, Ubuntu), dnf install ncurses-devel (Fedora)," >&2
	echo "  pkgin install ncurses (NetBSD); OpenBSD and FreeBSD have it in base. Or build without it:" >&2
	echo "    TTY_CURSES=no make tty      escape sequences written by hand, as the Windows build does" >&2
	exit 1
fi
echo "make: terminal front end: curses:${answer%%;*} ${answer#*;}" >&2
echo "$answer"
exit 0

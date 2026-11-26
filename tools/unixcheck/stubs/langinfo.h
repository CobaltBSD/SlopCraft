/* Stub <langinfo.h> for type-checking Unix code on Windows: src/tty_curses.c asks whether LC_CTYPE is UTF-8
 * (check_tty_curses.c). */
#ifndef STUB_LANGINFO_H
#define STUB_LANGINFO_H
typedef int nl_item;
#define CODESET 0
char *nl_langinfo(nl_item item);
#endif

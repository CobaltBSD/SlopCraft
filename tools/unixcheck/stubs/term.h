/* Stub <term.h> for type-checking src/tty_curses.c on Windows (check_tty_curses.c): the two low-level terminfo
 * calls it makes, with ncurses' prototypes (NCURSES_CONST comes from the stub <curses.h>, included first as the
 * real one must be).
 *
 * The real header also defines a macro for the long name of every terminfo capability - lines, columns, tab,
 * bell, newline, buttons, max_colors and some four hundred more - which take over any identifier of the same
 * name in a file that includes it. A handful of the likeliest are defined here as names that do not exist, so
 * that a local variable called one of them fails this check instead of a build on a real system. */
#ifndef STUB_TERM_H
#define STUB_TERM_H

typedef struct term TERMINAL;
extern TERMINAL *cur_term;
extern int setupterm(NCURSES_CONST char *term, int filedes, int *errret);
extern int del_curterm(TERMINAL *oterm);

#define lines stub_term_h_capability_lines
#define columns stub_term_h_capability_columns
#define tab stub_term_h_capability_tab
#define bell stub_term_h_capability_bell
#define newline stub_term_h_capability_newline
#define buttons stub_term_h_capability_buttons
#define max_colors stub_term_h_capability_max_colors
#define max_pairs stub_term_h_capability_max_pairs
#define init_file stub_term_h_capability_init_file
#define key_up stub_term_h_capability_key_up

#endif /* STUB_TERM_H */

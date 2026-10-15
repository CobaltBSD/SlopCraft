/* gui_bidi.c - FontRenderer.bidiReorder: what the font does to a string before drawing it when the language is a
 * right-to-left one (Arabic, Hebrew, Persian: LanguageMetadataSection's "bidirectional"):
 *
 *     Bidi bidi = new Bidi(new ArabicShaping(8).shape(string), 127);
 *     bidi.setReorderingMode(0);
 *     return bidi.writeReordered(2);
 *
 * with ICU4J 51.2 (icu4j-core-mojang). Both halves are ported here from that library and checked against it
 * (tests/test_gui.c runs the strings of tests/bidi/ through both):
 *
 *   ArabicShaping(LETTERS_SHAPE): every Arabic letter of U+0622..U+064A becomes its isolated / final / initial /
 *   medial presentation form (U+FE70..U+FEFC) by its neighbours' joining, lam followed by an alef becomes one
 *   lam-alef ligature and the alef is removed (LENGTH_GROW_SHRINK), and the harakat become their own presentation
 *   forms, medial over a joint. ICU 51's tables shape nothing beyond U+064A: the Persian and Urdu letters keep their
 *   code points (they still join their neighbours).
 *
 *   Bidi(text, DIRECTION_DEFAULT_RIGHT_TO_LEFT) + writeReordered(DO_MIRRORING): the Unicode 6.2 bidirectional
 *   algorithm with the paragraph level taken from the first strong character, RIGHT to left when there is none
 *   (127 is LEVEL_DEFAULT_RTL), the visual order written out with mirrored characters swapped in the RTL runs.
 *   ICU keeps boundary neutrals (BN) and the explicit codes in the output with the level of the character before.
 *
 * The bidi classes and mirror pairs are ICU's own (gui_bidi_tables.h, generated from that jar). Strings are UTF-8
 * here and UTF-16 inside, because ICU works on Java's chars: the shaper looks at units, the bidi algorithm at code
 * points. */
#include "gui.h"
#include <stdlib.h>
#include <string.h>
#include "gui_bidi_tables.h"

enum { B_L, B_R, B_EN, B_ES, B_ET, B_AN, B_CS, B_B, B_S, B_WS, B_ON, B_LRE, B_LRO, B_AL, B_RLE, B_RLO, B_PDF, B_NSM, B_BN };

static int bidi_class(uint32_t c) {
    if (c >= 0x10000) {   /* DerivedBidiClass defaults for the planes the table does not cover */
        if ((c >= 0x10800 && c <= 0x10FFF) || (c >= 0x1E800 && c <= 0x1EDFF) || (c >= 0x1EF00 && c <= 0x1EFFF)) return B_R;
        if (c >= 0x1EE00 && c <= 0x1EEFF) return B_AL;
        if (c >= 0xE0000 && c <= 0xE0FFF) return c >= 0xE0100 && c <= 0xE01EF ? B_NSM : B_BN;
        if ((c & 0xFFFE) == 0xFFFE) return B_BN;
        return B_L;
    }
    int lo = 0, hi = (int)(sizeof BIDI_RANGES / sizeof BIDI_RANGES[0]) - 1;
    while (lo < hi) {   /* last range starting at or before c */
        int mid = (lo + hi + 1) / 2;
        if (BIDI_RANGES[mid].start <= c) lo = mid; else hi = mid - 1;
    }
    return BIDI_RANGES[lo].cls;
}

static uint32_t bidi_mirror(uint32_t c) {
    if (c >= 0x10000) return c;
    int lo = 0, hi = (int)(sizeof BIDI_MIRRORS / sizeof BIDI_MIRRORS[0]) - 1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        if (BIDI_MIRRORS[mid].from == c) return BIDI_MIRRORS[mid].to;
        if (BIDI_MIRRORS[mid].from < c) lo = mid + 1; else hi = mid - 1;
    }
    return c;
}

/* ================================================================== ArabicShaping(LETTERS_SHAPE) */
/* ArabicShaping's tables, read out of ICU4J 51.2 */
static const uint16_t ARA_LINK[178] = {   /* U+0622..U+06D3 */
    0x1121,0x1321,0x1501,0x1721,0x1903,0x1D21,0x1F03,0x2301,0x2503,0x2903,0x2D03,0x3103,0x3503,0x3901,0x3B01,0x3D01,
    0x3F01,0x4103,0x4503,0x4903,0x4D03,0x5103,0x5503,0x5903,0x5D03,0x0000,0x0000,0x0000,0x0000,0x0000,0x0003,0x6103,
    0x6503,0x6903,0x6D13,0x7103,0x7503,0x7903,0x7D01,0x7F01,0x8103,0x0004,0x0004,0x0004,0x0004,0x0004,0x0004,0x0004,
    0x0004,0x0004,0x0004,0x0004,0x0000,0x0000,0x0000,0x0000,0x0000,0x0000,0x8501,0x8701,0x8901,0x8B01,0x0000,0x0000,
    0x0000,0x0000,0x0000,0x0000,0x0000,0x0000,0x0000,0x0000,0x0000,0x0000,0x0000,0x0000,0x0000,0x0000,0x0004,0x0000,
    0x0021,0x0021,0x0000,0x0021,0x0001,0x0001,0x0003,0x0003,0x0003,0x0003,0x0003,0x0003,0x0003,0x0003,0x0003,0x0003,
    0x0003,0x0003,0x0003,0x0003,0x0003,0x0003,0x0001,0x0001,0x0001,0x0001,0x0001,0x0001,0x0001,0x0001,0x0001,0x0001,
    0x0001,0x0001,0x0001,0x0001,0x0001,0x0001,0x0001,0x0001,0x0003,0x0003,0x0003,0x0003,0x0003,0x0003,0x0003,0x0003,
    0x0003,0x0003,0x0003,0x0003,0x0003,0x0003,0x0003,0x0003,0x0003,0x0003,0x0003,0x0003,0x0003,0x0003,0x0003,0x0003,
    0x0003,0x0003,0x0003,0x0003,0x0003,0x0003,0x0003,0x0003,0x0003,0x0003,0x0003,0x0003,0x0003,0x0003,0x0001,0x0003,
    0x0001,0x0001,0x0001,0x0001,0x0001,0x0001,0x0001,0x0001,0x0001,0x0001,0x0003,0x0001,0x0003,0x0003,0x0003,0x0003,
    0x0001,0x0001,
};
static const uint8_t PRES_LINK[141] = {   /* U+FE70..U+FEFC */
    0x03,0x03,0x03,0x00,0x03,0x00,0x03,0x03,0x03,0x03,0x03,0x03,0x03,0x03,0x03,0x03,
    0x00,0x20,0x21,0x20,0x21,0x00,0x01,0x20,0x21,0x00,0x02,0x03,0x01,0x20,0x21,0x00,
    0x02,0x03,0x01,0x00,0x01,0x00,0x02,0x03,0x01,0x00,0x02,0x03,0x01,0x00,0x02,0x03,
    0x01,0x00,0x02,0x03,0x01,0x00,0x02,0x03,0x01,0x00,0x01,0x00,0x01,0x00,0x01,0x00,
    0x01,0x00,0x02,0x03,0x01,0x00,0x02,0x03,0x01,0x00,0x02,0x03,0x01,0x00,0x02,0x03,
    0x01,0x00,0x02,0x03,0x01,0x00,0x02,0x03,0x01,0x00,0x02,0x03,0x01,0x00,0x02,0x03,
    0x01,0x00,0x02,0x03,0x01,0x00,0x02,0x03,0x01,0x00,0x02,0x03,0x01,0x10,0x12,0x13,
    0x11,0x00,0x02,0x03,0x01,0x00,0x02,0x03,0x01,0x00,0x02,0x03,0x01,0x00,0x01,0x00,
    0x01,0x00,0x02,0x03,0x01,0x00,0x01,0x00,0x01,0x00,0x01,0x00,0x01,
};
static const uint16_t CONVERT_FE_TO_06[141] = {
    0x064B,0x064B,0x064C,0x064C,0x064D,0x064D,0x064E,0x064E,0x064F,0x064F,0x0650,0x0650,0x0651,0x0651,0x0652,0x0652,
    0x0621,0x0622,0x0622,0x0623,0x0623,0x0624,0x0624,0x0625,0x0625,0x0626,0x0626,0x0626,0x0626,0x0627,0x0627,0x0628,
    0x0628,0x0628,0x0628,0x0629,0x0629,0x062A,0x062A,0x062A,0x062A,0x062B,0x062B,0x062B,0x062B,0x062C,0x062C,0x062C,
    0x062C,0x062D,0x062D,0x062D,0x062D,0x062E,0x062E,0x062E,0x062E,0x062F,0x062F,0x0630,0x0630,0x0631,0x0631,0x0632,
    0x0632,0x0633,0x0633,0x0633,0x0633,0x0634,0x0634,0x0634,0x0634,0x0635,0x0635,0x0635,0x0635,0x0636,0x0636,0x0636,
    0x0636,0x0637,0x0637,0x0637,0x0637,0x0638,0x0638,0x0638,0x0638,0x0639,0x0639,0x0639,0x0639,0x063A,0x063A,0x063A,
    0x063A,0x0641,0x0641,0x0641,0x0641,0x0642,0x0642,0x0642,0x0642,0x0643,0x0643,0x0643,0x0643,0x0644,0x0644,0x0644,
    0x0644,0x0645,0x0645,0x0645,0x0645,0x0646,0x0646,0x0646,0x0646,0x0647,0x0647,0x0647,0x0647,0x0648,0x0648,0x0649,
    0x0649,0x064A,0x064A,0x064A,0x064A,0x065C,0x065C,0x065D,0x065D,0x065E,0x065E,0x065F,0x065F,
};
static const uint8_t IRRELEVANT_POS[8] = {0x0, 0x2, 0x4, 0x6, 0x8, 0xA, 0xC, 0xE};
static const uint8_t SHAPE_TABLE[4][4][4] = {
    {{0,0,0,0}, {0,0,0,0}, {0,1,0,3}, {0,1,0,1}},
    {{0,0,2,2}, {0,0,1,2}, {0,1,1,2}, {0,1,1,3}},
    {{0,0,0,0}, {0,0,0,0}, {0,1,0,3}, {0,1,0,3}},
    {{0,0,1,2}, {0,0,1,2}, {0,1,1,2}, {0,1,1,3}},
};
#define IRRELEVANT 4
#define LAMTYPE 16
#define ALEFTYPE 32
#define LINKR 1
#define LINKL 2
#define LAMALEF_SPACE_SUB 0xFFFF

static int shape_link(uint16_t c) {   /* ArabicShaping.getLink */
    if (c >= 0x0622 && c <= 0x06D3) return ARA_LINK[c - 0x0622];
    if (c == 0x200D) return 3;
    if (c >= 0x206D && c <= 0x206F) return 4;
    if (c >= 0xFE70 && c <= 0xFEFC) return PRES_LINK[c - 0xFE70];
    return 0;
}

static int shape_special(uint16_t c) {   /* ArabicShaping.specialChar */
    if ((c > 0x0621 && c < 0x0626) || c == 0x0627 || (c > 0x062E && c < 0x0633) || (c > 0x0647 && c < 0x064A) || c == 0x0629)
        return 1;
    if (c >= 0x064B && c <= 0x0652) return 2;
    if ((c >= 0x0653 && c <= 0x0655) || c == 0x0670 || (c >= 0xFE70 && c <= 0xFE7F)) return 3;
    return 0;
}

static uint16_t shape_change_lam_alef(uint16_t c) {   /* ArabicShaping.changeLamAlef */
    switch (c) {
    case 0x0622: return 0x065C;
    case 0x0623: return 0x065D;
    case 0x0625: return 0x065E;
    case 0x0627: return 0x065F;
    default: return 0;
    }
}

/* ArabicShaping.shape with LETTERS_SHAPE | LENGTH_GROW_SHRINK | TEXT_DIRECTION_LOGICAL: internalShape inverts the
 * buffer, shapeUnicode(tashkeelFlag 0) walks it from the end (the logical start), handleGeneratedSpaces drops the
 * alefs a lam-alef ligature absorbed, and the buffer is inverted back. Returns the new length. */
static int arabic_shape(uint16_t *d, int len) {
    if (len <= 0) return len;
    for (int a = 0, b = len - 1; a < b; a++, b--) { uint16_t t = d[a]; d[a] = d[b]; d[b] = t; }
    for (int k = 0; k < len; k++)   /* normalize: presentation forms back to the base letters */
        if (d[k] >= 0xFE70 && d[k] <= 0xFEFC) d[k] = CONVERT_FE_TO_06[d[k] - 0xFE70];
    int lamalef_found = 0;
    int i = len - 1;
    int curr = shape_link(d[i]), next = 0, prev = 0, last = 0, last_pos = i, nx = -2, nw;
    while (i >= 0) {
        if ((curr & 0xFF00) > 0 || (d[i] >= 0x064B && d[i] <= 0x0652)) {
            nw = i - 1;
            nx = -2;
            while (nx < 0) {   /* the next character that is not transparent */
                if (nw == -1) { next = 0; nx = 0x7FFFFFFF; }
                else { next = shape_link(d[nw]); if ((next & IRRELEVANT) == 0) nx = nw; else nw--; }
            }
            if ((curr & ALEFTYPE) > 0 && (last & LAMTYPE) > 0) {
                lamalef_found = 1;
                uint16_t w = shape_change_lam_alef(d[i]);
                if (w != 0) {
                    d[i] = LAMALEF_SPACE_SUB;
                    d[last_pos] = w;
                    i = last_pos;
                }
                last = prev;
                curr = shape_link(w);
            }
            int flag = shape_special(d[i]);
            int shape = SHAPE_TABLE[next & 3][last & 3][curr & 3];
            if (flag == 1) {
                shape &= 1;
            } else if (flag == 2) {
                if ((last & LINKL) != 0 && (next & LINKR) != 0 && d[i] != 0x064C && d[i] != 0x064D &&
                    !((next & ALEFTYPE) == ALEFTYPE && (last & LAMTYPE) == LAMTYPE))
                    shape = 1;
                else
                    shape = 0;
            }
            if (flag == 2) d[i] = (uint16_t)(0xFE70 + IRRELEVANT_POS[d[i] - 0x064B] + shape);
            else d[i] = (uint16_t)(0xFE70 + (curr >> 8) + shape);
        }
        if ((curr & IRRELEVANT) == 0) { prev = last; last = curr; last_pos = i; }
        i--;
        if (i == nx) { curr = next; nx = -2; }
        else if (i != -1) curr = shape_link(d[i]);
    }
    if (lamalef_found) {   /* handleGeneratedSpaces, LAMALEF_RESIZE: the substituted alefs go */
        int k = 0;
        for (int j = 0; j < len; j++) if (d[j] != LAMALEF_SPACE_SUB) d[k++] = d[j];
        len = k;
    }
    for (int a = 0, b = len - 1; a < b; a++, b--) { uint16_t t = d[a]; d[a] = d[b]; d[b] = t; }
    return len;
}

/* ================================================================== Bidi (UAX #9, Unicode 6.2) */
#define BIDI_MAX_DEPTH 61

static int is_strong_ltr(int c) { return c == B_L; }
static int is_rtl(int c) { return c == B_R || c == B_AL; }
static int is_ni(int c) { return c == B_B || c == B_S || c == B_WS || c == B_ON; }
static int is_removed_x9(int c) { return c == B_LRE || c == B_RLE || c == B_LRO || c == B_RLO || c == B_PDF || c == B_BN; }

/* W1..W7, N1, N2, I1, I2 over the kept characters idx[0..m) of one segment (a level run, or the part of one between
 * paragraph separators) at embedding level `level` */
static void bidi_implicit(int *t, uint8_t *lev, const int *idx, int m, int level, int sos, int eos) {
    /* W1 */
    for (int k = 0; k < m; k++)
        if (t[idx[k]] == B_NSM) t[idx[k]] = k == 0 ? sos : t[idx[k - 1]];
    /* W2 */
    int strong = sos;
    for (int k = 0; k < m; k++) {
        int c = t[idx[k]];
        if (c == B_L || c == B_R || c == B_AL) strong = c;
        else if (c == B_EN && strong == B_AL) t[idx[k]] = B_AN;
    }
    /* W3 */
    for (int k = 0; k < m; k++) if (t[idx[k]] == B_AL) t[idx[k]] = B_R;
    /* W4 */
    for (int k = 1; k + 1 < m; k++) {
        int c = t[idx[k]], a = t[idx[k - 1]], b = t[idx[k + 1]];
        if (c == B_ES && a == B_EN && b == B_EN) t[idx[k]] = B_EN;
        else if (c == B_CS && a == B_EN && b == B_EN) t[idx[k]] = B_EN;
        else if (c == B_CS && a == B_AN && b == B_AN) t[idx[k]] = B_AN;
    }
    /* W5 */
    for (int k = 0; k < m; k++) {
        if (t[idx[k]] != B_ET) continue;
        int e = k;
        while (e < m && t[idx[e]] == B_ET) e++;
        int en = (k > 0 && t[idx[k - 1]] == B_EN) || (e < m && t[idx[e]] == B_EN);
        if (en) for (int q = k; q < e; q++) t[idx[q]] = B_EN;
        k = e - 1;
    }
    /* W6 */
    for (int k = 0; k < m; k++) {
        int c = t[idx[k]];
        if (c == B_ES || c == B_ET || c == B_CS) t[idx[k]] = B_ON;
    }
    /* W7 */
    strong = sos;
    for (int k = 0; k < m; k++) {
        int c = t[idx[k]];
        if (c == B_L || c == B_R) strong = c;
        else if (c == B_EN && strong == B_L) t[idx[k]] = B_L;
    }
    /* N1 / N2 */
    for (int k = 0; k < m; k++) {
        if (!is_ni(t[idx[k]])) continue;
        int e = k;
        while (e < m && is_ni(t[idx[e]])) e++;
        int before = k == 0 ? sos : t[idx[k - 1]];
        int after = e >= m ? eos : t[idx[e]];
        if (before == B_EN || before == B_AN) before = B_R;
        if (after == B_EN || after == B_AN) after = B_R;
        int dir = before == after && (before == B_L || before == B_R) ? before : ((level & 1) ? B_R : B_L);
        for (int q = k; q < e; q++) t[idx[q]] = dir;
        k = e - 1;
    }
    /* I1 / I2 */
    for (int k = 0; k < m; k++) {
        int c = t[idx[k]];
        uint8_t *l = &lev[idx[k]];
        *l = (uint8_t)level;
        if ((level & 1) == 0) {
            if (c == B_R) *l += 1;
            else if (c == B_AN || c == B_EN) *l += 2;
        } else if (c == B_L || c == B_EN || c == B_AN) {
            *l += 1;
        }
    }
}

/* Bidi.DirPropFlag masks (1 << class) */
#define F(c) (1 << (c))
#define MASK_LTR (F(B_L) | F(B_EN) | F(B_AN) | F(B_LRE) | F(B_LRO))
#define MASK_RTL (F(B_R) | F(B_AL) | F(B_RLE) | F(B_RLO))
#define MASK_EXPLICIT (F(B_LRE) | F(B_LRO) | F(B_RLE) | F(B_RLO) | F(B_PDF))
#define MASK_POSSIBLE_N (F(B_CS) | F(B_ES) | F(B_ET) | F(B_B) | F(B_S) | F(B_WS) | F(B_ON) | MASK_EXPLICIT | F(B_BN))
#define MASK_EMBEDDING (F(B_NSM) | MASK_POSSIBLE_N)
#define FLAG_E(level) ((level) & 1 ? F(B_RLE) : F(B_LRE))   /* DirPropFlagE */
#define FLAG_O(level) ((level) & 1 ? F(B_RLO) : F(B_LRO))   /* DirPropFlagO */
#define FLAG_LR(level) ((level) & 1 ? F(B_R) : F(B_L))       /* DirPropFlagLR */

enum { DIR_LTR, DIR_RTL, DIR_MIXED };

/* Bidi.directionFromFlags */
static int direction_from_flags(int flags) {
    if (!(flags & MASK_RTL) && !((flags & F(B_AN)) && (flags & MASK_POSSIBLE_N))) return DIR_LTR;
    if (!(flags & MASK_LTR)) return DIR_RTL;
    return DIR_MIXED;
}

/* Bidi.resolveExplicitLevels (X1..X9), every paragraph at once: each paragraph starts at its own level; a boundary
 * neutral or an explicit code gets the level of the last real character before it - across a paragraph separator
 * too - and a separator its paragraph's. An override is a flag on the level (0x80), so its characters are runs of
 * their own. Returns the direction the flags then give (the text may turn out all left-to-right or all right-to-left,
 * overrides and paragraph levels counted). */
static int bidi_explicit(const int *cls, int n, const uint8_t *para_of, int paras, int flags, uint8_t *elev) {
    int dir = direction_from_flags(flags);
    if (dir != DIR_MIXED && paras == 1) return dir;
    if (paras == 1 && !(flags & MASK_EXPLICIT)) {
        memset(elev, para_of[0], (size_t)n);
        return dir;
    }
    uint8_t stack[BIDI_MAX_DEPTH];
    int sp = 0, over60 = 0, over61 = 0;
    uint8_t level = para_of[0], emb = para_of[0];
    flags = 0;
    for (int i = 0; i < n; i++) {
        int c = cls[i];
        switch (c) {
        case B_LRE: case B_LRO: {
            int nl = (emb + 2) & 126;
            if (nl <= BIDI_MAX_DEPTH) {
                stack[sp++] = emb;
                emb = (uint8_t)(nl | (c == B_LRO ? 0x80 : 0));
            } else if ((emb & 0x7F) == BIDI_MAX_DEPTH) {
                over61++;
            } else {
                over60++;
            }
            flags |= F(B_BN);
            break;
        }
        case B_RLE: case B_RLO: {
            int nl = ((emb & 0x7F) + 1) | 1;
            if (nl <= BIDI_MAX_DEPTH) {
                stack[sp++] = emb;
                emb = (uint8_t)(nl | (c == B_RLO ? 0x80 : 0));
            } else {
                over61++;
            }
            flags |= F(B_BN);
            break;
        }
        case B_PDF:
            if (over61 > 0) over61--;
            else if (over60 > 0 && (emb & 0x7F) != BIDI_MAX_DEPTH) over60--;
            else if (sp > 0) emb = stack[--sp];
            flags |= F(B_BN);
            break;
        case B_B:
            sp = over60 = over61 = 0;
            level = para_of[i];
            if (i + 1 < n) emb = para_of[i + 1];
            flags |= F(B_B);
            break;
        case B_BN:
            flags |= F(B_BN);
            break;
        default:
            if (level != emb) {
                level = emb;
                flags |= (level & 0x80) ? FLAG_O(level) : FLAG_E(level);
            }
            if (!(level & 0x80)) flags |= F(c);
            break;
        }
        elev[i] = level;
    }
    if (flags & MASK_EMBEDDING) flags |= FLAG_LR(para_of[0]);
    return direction_from_flags(flags);
}

/* The implicit levels of a mixed text, as Bidi.setPara has them before adjustWSLevels: the level runs (X10) are the
 * maximal stretches of equal explicit levels over the whole text, paragraph boundaries included, each resolved
 * between sor and eor - the higher of its level and its neighbour's, the neighbour before being the previous run
 * unless the run starts a paragraph, when it is the paragraph's own level. Inside a run a paragraph separator starts
 * over (ICU's state tables reset on B), so the stretch on each side of one is resolved on its own against the run's
 * embedding direction. Override runs keep their level. */
static void bidi_implicit_runs(const int *cls, int n, const uint8_t *para_of, const uint8_t *elev, uint8_t *lev,
                               int *t, int *idx) {
    for (int k = 0; k < n; k++) t[k] = cls[k];
    int eor = ((signed char)para_of[0] < (signed char)elev[0] ? elev[0] : para_of[0]) & 1;
    int limit = 0;
    do {
        int start = limit;
        uint8_t rl = elev[start];
        int sor = start > 0 && cls[start - 1] == B_B ? (para_of[start] & 1) : eor;
        while (++limit < n && elev[limit] == rl) {}
        uint8_t next = limit < n ? elev[limit] : para_of[n - 1];
        eor = ((rl & 0x7F) < (next & 0x7F) ? next : rl) & 1;
        int base = rl & 0x7F;
        if (rl & 0x80) {
            for (int k = start; k < limit; k++) lev[k] = (uint8_t)base;
            continue;
        }
        int m = 0, seg_sos = sor ? B_R : B_L;
        for (int k = start; k <= limit; k++) {
            if (k < limit && is_removed_x9(t[k])) { lev[k] = (uint8_t)base; continue; }
            if (k < limit && t[k] != B_B) { idx[m++] = k; continue; }
            int seg_eos = k == limit ? (eor ? B_R : B_L) : ((base & 1) ? B_R : B_L);
            bidi_implicit(t, lev, idx, m, base, seg_sos, seg_eos);
            m = 0;
            if (k < limit) { lev[k] = (uint8_t)base; seg_sos = (base & 1) ? B_R : B_L; }
        }
    } while (limit < n);
}

/* FontRenderer.bidiReorder over UTF-16 units; returns the new length (out has room for n units) */
static int bidi_reorder_units(const uint16_t *in, int n, uint16_t *out) {
    uint16_t *buf = malloc(sizeof(uint16_t) * (size_t)(n + 1));
    memcpy(buf, in, sizeof(uint16_t) * (size_t)n);
    n = arabic_shape(buf, n);
    /* code points */
    uint32_t *cp = malloc(sizeof(uint32_t) * (size_t)(n + 1));
    int *cls = malloc(sizeof(int) * (size_t)(n + 1)), *t = malloc(sizeof(int) * (size_t)(n + 1));
    uint8_t *lev = malloc((size_t)n + 1);
    int *idx = malloc(sizeof(int) * (size_t)(n + 1));
    int m = 0;
    for (int k = 0; k < n; k++) {
        uint32_t c = buf[k];
        if (c >= 0xD800 && c <= 0xDBFF && k + 1 < n && buf[k + 1] >= 0xDC00 && buf[k + 1] <= 0xDFFF) {
            c = 0x10000 + ((c - 0xD800) << 10) + (buf[k + 1] - 0xDC00);
            k++;
        }
        cp[m] = c;
        cls[m] = bidi_class(c);
        m++;
    }
    /* Bidi.getDirProps: the paragraph levels - P2 / P3 with LEVEL_DEFAULT_RTL, each paragraph ending after its B
     * (a CR followed by LF ends nothing) - and the flags of every class present plus the first paragraph's level */
    uint8_t *para_of = malloc((size_t)m + 1), *elev = malloc((size_t)m + 1);
    int paras = 0, flags = 0;
    for (int ps = 0; ps < m;) {
        int pe = ps;
        while (pe < m && !(cls[pe] == B_B && !(cp[pe] == 0x0D && pe + 1 < m && cp[pe + 1] == 0x0A))) pe++;
        if (pe < m) pe++;
        int para = 1;
        for (int k = ps; k < pe; k++) {
            if (is_strong_ltr(cls[k])) { para = 0; break; }
            if (is_rtl(cls[k])) { para = 1; break; }
        }
        memset(para_of + ps, para, (size_t)(pe - ps));
        paras++;
        ps = pe;
    }
    for (int q = 0; q < m; q++) flags |= F(cls[q]);
    if (m > 0) flags |= FLAG_LR(para_of[0]);
    int dir = m > 0 ? bidi_explicit(cls, m, para_of, paras, flags, elev) : DIR_LTR;
    if (dir != DIR_MIXED) {
        /* all one direction: Bidi.setPara takes the first paragraph's level up to the next even (LTR) or odd (RTL)
         * one and puts the whole text there, its separators and white space included */
        uint8_t pl = m > 0 ? para_of[0] : 0;
        pl = dir == DIR_LTR ? (uint8_t)((pl + 1) & ~1) : (uint8_t)(pl | 1);
        memset(lev, pl, (size_t)m);
    } else {
        bidi_implicit_runs(cls, m, para_of, elev, lev, t, idx);
    /* Bidi.adjustWSLevels (L1, the ICU way): the white space, boundary neutrals and explicit codes before a B or an
     * S, or at the end of the text, and the B / S themselves, go to the paragraph level; any other boundary neutral
     * or explicit code takes the level of the character after it */
    int k = m;
    while (k > 0) {
        while (k > 0 && (cls[k - 1] == B_WS || cls[k - 1] == B_B || cls[k - 1] == B_S || is_removed_x9(cls[k - 1]))) {
            k--;
            lev[k] = para_of[k];
        }
        while (k > 0) {
            k--;
            if (is_removed_x9(cls[k])) lev[k] = lev[k + 1];
            else if (cls[k] == B_B || cls[k] == B_S) { lev[k] = para_of[k]; break; }
        }
    }
    }
    /* L2 over the whole text, which ICU reorders as one line across its paragraphs: from the highest level down to
     * the lowest odd one, every run at or above that level is reversed */
    int maxl = 0, minodd = 255;
    int *order = malloc(sizeof(int) * (size_t)(m + 1));
    for (int q = 0; q < m; q++) {
        order[q] = q;
        if (lev[q] > maxl) maxl = lev[q];
        if ((lev[q] & 1) && lev[q] < minodd) minodd = lev[q];
    }
    for (int l = maxl; l >= minodd && l > 0; l--) {
        for (int q = 0; q < m;) {
            if (lev[order[q]] < l) { q++; continue; }
            int e = q;
            while (e < m && lev[order[e]] >= l) e++;
            for (int a = q, b = e - 1; a < b; a++, b--) { int tmp = order[a]; order[a] = order[b]; order[b] = tmp; }
            q = e;
        }
    }
    /* writeReordered(DO_MIRRORING): a character at an odd level is replaced by its mirror */
    int o = 0;
    for (int q = 0; q < m; q++) {
        uint32_t c = cp[order[q]];
        if (lev[order[q]] & 1) c = bidi_mirror(c);
        if (c >= 0x10000) {
            out[o++] = (uint16_t)(0xD800 + ((c - 0x10000) >> 10));
            out[o++] = (uint16_t)(0xDC00 + ((c - 0x10000) & 0x3FF));
        } else {
            out[o++] = (uint16_t)c;
        }
    }
    free(order);
    free(para_of);
    free(elev);
    free(buf); free(cp); free(cls); free(t); free(lev); free(idx);
    return o;
}

/* ================================================================== UTF-8 face */
static int utf8_to_units(const char *s, uint16_t *u, int max) {
    const uint8_t *p = (const uint8_t *)s;
    int n = 0;
    while (*p && n + 2 < max) {
        uint32_t c = *p;
        int len = 1;
        if (c >= 0xF0 && p[1] && p[2] && p[3]) { c = (c & 7) << 18 | (p[1] & 63) << 12 | (p[2] & 63) << 6 | (p[3] & 63); len = 4; }
        else if (c >= 0xE0 && p[1] && p[2]) { c = (c & 15) << 12 | (p[1] & 63) << 6 | (p[2] & 63); len = 3; }
        else if (c >= 0xC0 && p[1]) { c = (c & 31) << 6 | (p[1] & 63); len = 2; }
        p += len;
        if (c >= 0x10000) { u[n++] = (uint16_t)(0xD800 + ((c - 0x10000) >> 10)); u[n++] = (uint16_t)(0xDC00 + ((c - 0x10000) & 0x3FF)); }
        else u[n++] = (uint16_t)c;
    }
    return n;
}

static void units_to_utf8(const uint16_t *u, int n, char *out, size_t max) {
    size_t o = 0;
    for (int k = 0; k < n; k++) {
        uint32_t c = u[k];
        if (c >= 0xD800 && c <= 0xDBFF && k + 1 < n && u[k + 1] >= 0xDC00 && u[k + 1] <= 0xDFFF) {
            c = 0x10000 + ((c - 0xD800) << 10) + (u[k + 1] - 0xDC00);
            k++;
        }
        char enc[4];
        int len;
        if (c < 0x80) { enc[0] = (char)c; len = 1; }
        else if (c < 0x800) { enc[0] = (char)(0xC0 | c >> 6); enc[1] = (char)(0x80 | (c & 63)); len = 2; }
        else if (c < 0x10000) { enc[0] = (char)(0xE0 | c >> 12); enc[1] = (char)(0x80 | (c >> 6 & 63)); enc[2] = (char)(0x80 | (c & 63)); len = 3; }
        else { enc[0] = (char)(0xF0 | c >> 18); enc[1] = (char)(0x80 | (c >> 12 & 63)); enc[2] = (char)(0x80 | (c >> 6 & 63)); enc[3] = (char)(0x80 | (c & 63)); len = 4; }
        if (o + (size_t)len >= max) break;
        memcpy(out + o, enc, (size_t)len);
        o += (size_t)len;
    }
    out[o] = 0;
}

/* FontRenderer.bidiReorder: in and out are UTF-8; out gets at most max - 1 bytes */
void font_bidi_reorder(const char *in, char *out, size_t max) {
    size_t l = strlen(in);
    int cap = (int)l + 4;
    uint16_t *u = malloc(sizeof(uint16_t) * (size_t)cap), *r = malloc(sizeof(uint16_t) * (size_t)cap);
    int n = utf8_to_units(in, u, cap);
    n = bidi_reorder_units(u, n, r);
    units_to_utf8(r, n, out, max);
    free(u);
    free(r);
}

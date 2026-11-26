# Writes tests/bidi/cases.txt: fixed and random strings for FontRenderer.bidiReorder (src/gui_bidi.c). Each line is
# the string with every UTF-16 unit written as a backslash, "u" and four hex digits. tests/bidi/expected.txt is what
# ICU4J 51.2 - the library Minecraft 1.12.2 ships - makes of each line (GenBidi.java "reorder"); tests/test_gui.c
# compares gui_bidi.c against it. From the project root:
#
#   python tests/bidi/gencases.py
#   javac -encoding UTF-8 -cp libraries/com/ibm/icu/icu4j-core-mojang/51.2/icu4j-core-mojang-51.2.jar \
#         -d build/tmp tests/bidi/GenBidi.java
#   java -cp "libraries/com/ibm/icu/icu4j-core-mojang/51.2/icu4j-core-mojang-51.2.jar;build/tmp" \
#         GenBidi reorder tests/bidi/cases.txt tests/bidi/expected.txt
#
# (tools/gen/GenBidiTables.java regenerates src/gui_bidi_tables.h, the class and mirror tables, from the same jar.)
import random


def chars(*codes):
    return [chr(c) for c in codes]


def span(a, b):
    return [chr(c) for c in range(a, b)]


random.seed(1122)
pools = [
    (30, span(0x61, 0x7b) + span(0x41, 0x5b)),                                # Latin letters
    (10, span(0x30, 0x3a)),                                                   # European digits
    (14, [' ']),
    (8, list('()[]<>{},.:/-+%$#!?;"\'')),
    (4, chars(0xa7)),                                                         # the section sign
    (14, span(0x5d0, 0x5eb)),                                                 # Hebrew letters
    (3, span(0x5b0, 0x5be)),                                                  # Hebrew points (NSM)
    (40, span(0x621, 0x63b) + span(0x641, 0x64b)),                            # Arabic letters
    (8, span(0x64b, 0x653)),                                                  # harakat
    (5, chars(0x67e, 0x686, 0x6a9, 0x6af, 0x6cc, 0x698, 0x671, 0x6c1, 0x6d2)),  # Persian / Urdu letters
    (5, span(0x660, 0x66a) + span(0x6f0, 0x6fa)),                             # Arabic-Indic digits
    (2, chars(0x60c, 0x61b, 0x61f, 0x66a, 0x66b, 0x66c)),                     # Arabic punctuation
    (2, chars(0x640)),                                                        # tatweel
    (8, [chr(0x644) + chr(0x627), chr(0x644) + chr(0x622), chr(0x644) + chr(0x623), chr(0x644) + chr(0x625),
         chr(0x644) + chr(0x64e) + chr(0x627)]),                              # lam-alef
    (1, chars(0x200d, 0x200c, 0x200e, 0x200f, 0xad)),                         # joiners, marks, soft hyphen
    (1, chars(0x202a, 0x202b, 0x202c, 0x202d, 0x202e)),                       # embeddings and overrides
    (1, chars(0x9, 0xa)),                                                     # tab, newline
    (2, chars(0xfe8d, 0xfef5, 0xfefb, 0xfe91)),                               # presentation forms
    (1, chars(0xab, 0xbb, 0x2264, 0x2265, 0x221a, 0x20ac, 0xb0)),
]
weights = [w for w, _ in pools]


def text(*codes):
    return ''.join(chr(c) if isinstance(c, int) else c for c in codes)


lines = ['', 'abc', '123', '12 34', '!!!', '  ', 'x ', '(abc)', '1+1=2',
         text(0x645, 0x631, 0x62d, 0x628, 0x627),                                    # marhaba
         text(0x644, 0x627), text(0x627, 0x644, 0x644, 0x647),
         text(0x5e9, 0x5dc, 0x5d5, 0x5dd, ' ', 0x5e2, 0x5d5, 0x5dc, 0x5dd),
         text('abc ', 0x5e9, 0x5dc, 0x5d5, 0x5dd, ' def'),
         text(0xa7, 'e', 0x645, 0x631, 0x62d, 0x628, 0x627, ' ', 0xa7, 'f123'),
         text('(', 0x645, 0x631, 0x62d, 0x628, 0x627, ')'),
         text(0x641, 0x627, 0x631, 0x633, 0x6cc), text(0x6cc),
         text('<Player> ', 0x633, 0x644, 0x627, 0x645), text('a', 0x5d0), text(0x5d0, 'a'), text(0x5d0, ' ')]
for i in range(1500):
    n = random.randint(1, 40)
    s = ''
    for k in range(n):
        s += random.choice(random.choices(pools, weights)[0][1])
    lines.append(s)


def esc(s):
    return ''.join(chr(92) + 'u%04X' % ord(c) for c in s)


with open('tests/bidi/cases.txt', 'w', encoding='utf-8', newline='\n') as f:
    f.write('\n'.join(esc(s) for s in lines) + '\n')
print(len(lines))

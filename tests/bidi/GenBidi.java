import com.ibm.icu.lang.UCharacter;
import com.ibm.icu.text.ArabicShaping;
import com.ibm.icu.text.Bidi;
import java.io.*;
import java.nio.charset.StandardCharsets;

/* GenBidi.java - with the ICU4J 51.2 that Minecraft 1.12.2 ships (icu4j-core-mojang-51.2.jar on the class path):
 *   GenBidi tables src/gui_bidi_tables.h        the bidi class ranges and mirror pairs src/gui_bidi.c uses
 *   GenBidi reorder <cases> <expected>          FontRenderer.bidiReorder of each line, for tests/test_gui.c
 * See tests/bidi/gencases.py for the command lines. */
public class GenBidi {
    public static void main(String[] a) throws Exception {
        if (a[0].equals("tables")) tables(a[1]);
        else reorder(a[1], a[2]);
    }

    static void tables(String out) throws Exception {
        PrintWriter w = new PrintWriter(new OutputStreamWriter(new FileOutputStream(out), StandardCharsets.UTF_8));
        w.println("/* gui_bidi_tables.h - generated from ICU4J 51.2 (com.ibm.icu:icu4j-core-mojang:51.2, the ICU that Minecraft");
        w.println(" * 1.12.2 runs FontRenderer.bidiReorder on): the BMP's bidi classes as ranges (UCharacter.getDirection), the");
        w.println(" * mirroring pairs (UCharacter.getMirror).");
        w.println(" * Do not edit by hand; regenerate with GenBidi.java (tests/bidi/GenBidi.java). */");
        w.println();
        w.println("/* class indices: L R EN ES ET AN CS B S WS ON LRE LRO AL RLE RLO PDF NSM BN (UCharacterDirection) */");
        w.println("static const struct { uint16_t start; uint8_t cls; } BIDI_RANGES[] = {");
        int prev = -1, n = 0;
        StringBuilder sb = new StringBuilder();
        for (int c = 0; c < 0x10000; c++) {
            int d = UCharacter.getDirection(c);
            if (d != prev) {
                sb.append(String.format("{0x%04X,%d},", c, d));
                if (++n % 8 == 0) sb.append("\n");
                prev = d;
            }
        }
        w.println(sb.toString());
        w.println("};");
        w.println();
        w.println("static const struct { uint16_t from, to; } BIDI_MIRRORS[] = {");
        sb = new StringBuilder();
        n = 0;
        for (int c = 0; c < 0x10000; c++) {
            int m = UCharacter.getMirror(c);
            if (m != c && m < 0x10000) {
                sb.append(String.format("{0x%04X,0x%04X},", c, m));
                if (++n % 8 == 0) sb.append("\n");
            }
        }
        w.println(sb.toString());
        w.println("};");
        w.println();
        w.close();
    }

    /* each input line: the text with backslash-u escapes; each output line: bidiReorder(text), escaped */
    static void reorder(String in, String out) throws Exception {
        BufferedReader r = new BufferedReader(new InputStreamReader(new FileInputStream(in), StandardCharsets.UTF_8));
        PrintWriter w = new PrintWriter(new OutputStreamWriter(new FileOutputStream(out), StandardCharsets.UTF_8));
        String line;
        while ((line = r.readLine()) != null) {
            String s = unescape(line);
            String res;
            try {
                Bidi bidi = new Bidi(new ArabicShaping(8).shape(s), 127);
                bidi.setReorderingMode(0);
                res = bidi.writeReordered(2);
            } catch (Exception e) {
                res = s;
            }
            w.println(escape(res));
        }
        w.close();
    }

    static String unescape(String s) {
        StringBuilder b = new StringBuilder();
        for (int i = 0; i < s.length(); i++) {
            char c = s.charAt(i);
            if (c == '\\' && i + 5 < s.length() && s.charAt(i + 1) == 'u') {
                b.append((char)Integer.parseInt(s.substring(i + 2, i + 6), 16));
                i += 5;
            } else b.append(c);
        }
        return b.toString();
    }

    static String escape(String s) {
        StringBuilder b = new StringBuilder();
        for (int i = 0; i < s.length(); i++) b.append(String.format("\\u%04X", (int)s.charAt(i)));
        return b.toString();
    }
}

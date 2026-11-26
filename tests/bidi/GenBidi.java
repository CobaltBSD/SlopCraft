import com.ibm.icu.text.ArabicShaping;
import com.ibm.icu.text.Bidi;
import java.io.*;
import java.nio.charset.StandardCharsets;

/* GenBidi.java - with the ICU4J 51.2 that Minecraft 1.12.2 ships (icu4j-core-mojang-51.2.jar on the class path):
 *   GenBidi reorder <cases> <expected>          FontRenderer.bidiReorder of each line, for tests/test_gui.c
 * See tests/bidi/gencases.py for the command lines. The bidi class and mirror tables src/gui_bidi.c uses come from
 * the same jar, by tools/gen/GenBidiTables.java. */
public class GenBidi {
    public static void main(String[] a) throws Exception {
        reorder(a[1], a[2]);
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

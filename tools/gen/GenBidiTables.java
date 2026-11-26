import com.ibm.icu.lang.UCharacter;
import java.io.*;
import java.nio.charset.StandardCharsets;

/* GenBidiTables.java - writes src/gui_bidi_tables.h, the bidi class ranges and mirror pairs src/gui_bidi.c uses, from
 * the ICU4J 51.2 that Minecraft 1.12.2 ships (icu4j-core-mojang-51.2.jar on the class path). The output is checked in;
 * this runs only if that ICU ever changes. From the project root, on the Java 8 JDK (";" for ":" on Windows):
 *
 *   javac -encoding UTF-8 -cp libraries/com/ibm/icu/icu4j-core-mojang/51.2/icu4j-core-mojang-51.2.jar \
 *         -d build/tmp tools/gen/GenBidiTables.java
 *   java -cp "libraries/com/ibm/icu/icu4j-core-mojang/51.2/icu4j-core-mojang-51.2.jar:build/tmp" \
 *         GenBidiTables src/gui_bidi_tables.h
 *
 * The tables are ICU's data, and NOTICE carries ICU's licence for them. The strings tests/test_gui.c checks
 * gui_bidi.c with are made by tests/bidi/GenBidi.java, from the same jar. */
public class GenBidiTables {
    public static void main(String[] a) throws Exception {
        System.setProperty("line.separator", "\n");   /* LF on every system, as the repository stores it */
        PrintWriter w = new PrintWriter(new OutputStreamWriter(new FileOutputStream(a[0]), StandardCharsets.UTF_8));
        w.println("/* gui_bidi_tables.h - generated from ICU4J 51.2 (com.ibm.icu:icu4j-core-mojang:51.2, the ICU that Minecraft");
        w.println(" * 1.12.2 runs FontRenderer.bidiReorder on): the BMP's bidi classes as ranges (UCharacter.getDirection), the");
        w.println(" * mirroring pairs (UCharacter.getMirror).");
        w.println(" * Do not edit by hand; regenerate with tools/gen/GenBidiTables.java. */");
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
}

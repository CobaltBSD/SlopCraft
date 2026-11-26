import java.text.*;
import java.util.*;

/* DatePats.java - new SimpleDateFormat() of every locale Java 8 knows: DateFormat.SHORT date and time, with its am/pm
 * words, as the rows of src/gui_dateformats.h. Run with a Java 8 runtime (the JRE locale data 1.12.2 runs on):
 *   javac -encoding UTF-8 -d build/tmp tools/gen/DatePats.java && java -cp build/tmp DatePats */
public class DatePats {
    public static void main(String[] a) throws Exception {
        Locale[] ls = Locale.getAvailableLocales();
        TreeMap<String, String> out = new TreeMap<>();
        for (Locale l : ls) {
            if (!l.getVariant().isEmpty() || !l.getScript().isEmpty()) continue;
            Locale.setDefault(l);
            SimpleDateFormat f = new SimpleDateFormat();
            String pat = f.toPattern();
            String[] ampm = f.getDateFormatSymbols().getAmPmStrings();
            String key = l.getLanguage() + (l.getCountry().isEmpty() ? "" : "_" + l.getCountry());
            StringBuilder b = new StringBuilder();
            b.append("{\"").append(key).append("\", \"").append(esc(pat)).append("\", \"").append(esc(ampm[0])).append("\", \"").append(esc(ampm[1])).append("\"},");
            out.put(key, b.toString());
        }
        for (String v : out.values()) System.out.println(v);
    }

    static String esc(String s) {
        StringBuilder b = new StringBuilder();
        byte[] u = s.getBytes(java.nio.charset.StandardCharsets.UTF_8);
        boolean hex = false;
        for (byte x : u) {
            int c = x & 255;
            boolean isHex = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
            if (c < 0x20 || c >= 0x7f || c == '"' || c == 92) { b.append(String.format("%cx%02X", (char)92, c)); hex = true; continue; }
            if (hex && isHex) b.append("\" \"");
            b.append((char)c);
            hex = false;
        }
        return b.toString();
    }
}

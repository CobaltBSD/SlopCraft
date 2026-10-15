import java.net.IDN;
import java.io.*;

/* Idn.java - tests/gen/idn_expected.txt: for each address of tests/gen/idn_cases.txt ({XXXX} = a code point), "1"
 * when GuiScreenAddServer.addressFilter takes it (java.net.IDN.toASCII of the part before the first colon), else "0".
 *   javac -encoding UTF-8 -d build/tmp tests/gen/Idn.java
 *   java -cp build/tmp Idn tests/gen/idn_cases.txt > tests/gen/idn_expected.txt   (with a Java 8 runtime) */
public class Idn {
    public static void main(String[] a) throws Exception {
        BufferedReader r = new BufferedReader(new InputStreamReader(new FileInputStream(a[0]), "UTF-8"));
        String line;
        while ((line = r.readLine()) != null) {
            StringBuilder t = new StringBuilder();
            for (int i = 0; i < line.length(); i++) {
                char c = line.charAt(i);
                if (c == 0x7b) { int e = line.indexOf(0x7d, i); t.appendCodePoint(Integer.parseInt(line.substring(i + 1, e), 16)); i = e; }
                else t.append(c);
            }
            String s = t.toString();
            boolean ok;
            String[] parts = s.split(":");
            if (s.isEmpty() || parts.length == 0) ok = true;
            else {
                try { IDN.toASCII(parts[0]); ok = true; } catch (IllegalArgumentException e) { ok = false; }
            }
            System.out.println((ok ? "1 " : "0 ") + line);
        }
    }
}

/* AsmFromJdk - ASM's tree, commons, util and signature packages for Forge coremods, out of the JDK itself.
 *
 * A coremod's IClassTransformer is written against org.objectweb.asm, nearly always its tree API (ClassNode,
 * MethodNode, InsnList), which Forge ships as asm-all. The class path here carries ASM's core (asm-9.6.jar) and no
 * more; but every JDK since 9 has a copy of all of ASM inside java.base, as jdk.internal.org.objectweb.asm. This
 * copies the packages the core jar lacks out of the running JDK's module image and renames them to
 * org.objectweb.asm.*, with the JDK's own ClassRemapper - no download, and the version is whatever the build JDK
 * carries (ASM 8 or later, which reads every class file a 1.12.2 mod has).
 *
 *   java --add-exports java.base/jdk.internal.org.objectweb.asm=ALL-UNNAMED \
 *        --add-exports java.base/jdk.internal.org.objectweb.asm.commons=ALL-UNNAMED AsmFromJdk out.jar
 */
import java.io.IOException;
import java.io.OutputStream;
import java.net.URI;
import java.nio.file.FileSystem;
import java.nio.file.FileSystems;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.Paths;
import java.util.ArrayList;
import java.util.Collections;
import java.util.List;
import java.util.jar.JarEntry;
import java.util.jar.JarOutputStream;
import java.util.stream.Stream;

import jdk.internal.org.objectweb.asm.ClassReader;
import jdk.internal.org.objectweb.asm.ClassWriter;
import jdk.internal.org.objectweb.asm.commons.ClassRemapper;
import jdk.internal.org.objectweb.asm.commons.Remapper;

public final class AsmFromJdk {
    private static final String FROM = "jdk/internal/org/objectweb/asm/", TO = "org/objectweb/asm/";
    // the core (org.objectweb.asm itself) comes from asm-9.6.jar; these are what it lacks
    private static final String[] PACKAGES = {"tree", "commons", "util", "signature"};

    public static void main(String[] args) throws IOException {
        if (args.length != 1) { System.err.println("usage: AsmFromJdk out.jar"); System.exit(2); }
        FileSystem jrt = FileSystems.getFileSystem(URI.create("jrt:/"));
        Path base = jrt.getPath("/modules/java.base/" + FROM);
        Remapper rename = new Remapper() {
            @Override
            public String map(String internalName) {
                return internalName.startsWith(FROM) ? TO + internalName.substring(FROM.length()) : internalName;
            }
        };
        List<Path> classes = new ArrayList<>();
        for (String p : PACKAGES) {
            Path dir = base.resolve(p);
            if (!Files.isDirectory(dir)) { System.err.println("asm: this JDK has no " + FROM + p); continue; }
            try (Stream<Path> s = Files.walk(dir)) { s.filter(f -> f.toString().endsWith(".class")).forEach(classes::add); }
        }
        Collections.sort(classes);
        int n = 0;
        try (OutputStream o = Files.newOutputStream(Paths.get(args[0])); JarOutputStream jar = new JarOutputStream(o)) {
            for (Path f : classes) {
                ClassReader r = new ClassReader(Files.readAllBytes(f));
                ClassWriter w = new ClassWriter(0);
                r.accept(new ClassRemapper(w, rename), 0);
                String name = TO + base.relativize(f).toString().replace('\\', '/');
                jar.putNextEntry(new JarEntry(name));
                jar.write(w.toByteArray());
                jar.closeEntry();
                n++;
            }
        }
        System.out.println("asm: " + n + " classes of the JDK's ASM as org.objectweb.asm.* in " + args[0]);
    }
}

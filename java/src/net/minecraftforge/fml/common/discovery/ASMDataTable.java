/* Forge 1.12.2 API, written from scratch for SlopCraft: the class annotations found by slopcraft.forge.ClassScanner. */
package net.minecraftforge.fml.common.discovery;

import java.util.*;

public class ASMDataTable {
    public static final class ASMData {
        private final String annotationName, className, objectName;
        private final Map<String, Object> annotationInfo;
        public ASMData(String annotationName, String className, String objectName, Map<String, Object> info) {
            this.annotationName = annotationName; this.className = className; this.objectName = objectName; annotationInfo = info;
        }
        public String getAnnotationName() { return annotationName; }
        public String getClassName() { return className; }
        public String getObjectName() { return objectName; }
        public Map<String, Object> getAnnotationInfo() { return annotationInfo; }
    }
    private final Map<String, Set<ASMData>> byAnnotation = new HashMap<>();
    public void addASMData(String annotation, String className, String objectName, Map<String, Object> info) {
        byAnnotation.computeIfAbsent(annotation, k -> new LinkedHashSet<>()).add(new ASMData(annotation, className, objectName, info));
    }
    public Set<ASMData> getAll(String annotation) { Set<ASMData> s = byAnnotation.get(annotation); return s == null ? Collections.emptySet() : s; }
}

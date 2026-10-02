/* Forge 1.12.2 API, written from scratch for SlopCraft: the class annotations found by slopcraft.forge.ClassScanner. */
package net.minecraftforge.fml.common.discovery;

import java.util.*;

public class ASMDataTable {
    public static final class ASMData {
        private final String annotationName, className, objectName;
        private final Map<String, Object> annotationInfo;
        private ModCandidate candidate;
        public ASMData(String annotationName, String className, String objectName, Map<String, Object> info) {
            this.annotationName = annotationName; this.className = className; this.objectName = objectName; annotationInfo = info;
        }
        public ASMData(ModCandidate candidate, String annotationName, String className, String objectName, Map<String, Object> info) {
            this(annotationName, className, objectName, info);
            this.candidate = candidate;
        }
        /** the jar the annotated class came from */
        public ModCandidate getCandidate() { return candidate; }
        public ASMData copy(Map<String, Object> newAnnotationInfo) { return new ASMData(candidate, annotationName, className, objectName, newAnnotationInfo); }
        public String getAnnotationName() { return annotationName; }
        public String getClassName() { return className; }
        public String getObjectName() { return objectName; }
        public Map<String, Object> getAnnotationInfo() { return annotationInfo; }
    }
    private final Map<String, Set<ASMData>> byAnnotation = new HashMap<>();
    public void addASMData(String annotation, String className, String objectName, Map<String, Object> info) {
        byAnnotation.computeIfAbsent(annotation, k -> new LinkedHashSet<>()).add(new ASMData(annotation, className, objectName, info));
    }
    public void addASMData(ModCandidate candidate, String annotation, String className, String objectName, Map<String, Object> info) {
        byAnnotation.computeIfAbsent(annotation, k -> new LinkedHashSet<>()).add(new ASMData(candidate, annotation, className, objectName, info));
    }
    /** SlopCraft: a jar none of whose mods is loaded (a required mod is missing) leaves the table, so another mod
     *  that looks its plugins up by annotation (Hwyla's @WailaPlugin, JEI's @JEIPlugin) does not find classes of a mod
     *  that is not there */
    public void sc_removeCandidate(java.io.File jar) {
        for (Set<ASMData> s : byAnnotation.values())
            s.removeIf(d -> d.getCandidate() != null && jar.equals(d.getCandidate().getModContainer()));
    }
    /** Forge's: every annotation found in the jar a mod came from, by annotation name (LLibrary finds its
     *  @NetworkWrapper fields this way) */
    public com.google.common.collect.SetMultimap<String, ASMData> getAnnotationsFor(net.minecraftforge.fml.common.ModContainer container) {
        com.google.common.collect.SetMultimap<String, ASMData> out = com.google.common.collect.HashMultimap.create();
        java.io.File source = container == null ? null : container.getSource();
        if (source == null) return out;
        for (Map.Entry<String, Set<ASMData>> e : byAnnotation.entrySet())
            for (ASMData d : e.getValue())
                if (d.getCandidate() != null && source.equals(d.getCandidate().getModContainer())) out.put(e.getKey(), d);
        return out;
    }
    public Set<ASMData> getAll(String annotation) { Set<ASMData> s = byAnnotation.get(annotation); return s == null ? Collections.emptySet() : s; }
}

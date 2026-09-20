/* Minecraft 1.12.2 API (MCP names; SRG names are applied by java/tools/Reobf), written from scratch for SlopCraft. */
package net.minecraft.util;

import java.util.Locale;

public class ResourceLocation implements Comparable<ResourceLocation> {
    protected final String namespace;
    protected final String path;

    protected ResourceLocation(int unused, String... parts) {
        namespace = parts[0] == null || parts[0].isEmpty() ? "minecraft" : parts[0].toLowerCase(Locale.ROOT);
        path = parts[1].toLowerCase(Locale.ROOT);
    }
    public ResourceLocation(String location) { this(0, splitObjectName(location)); }
    public ResourceLocation(String namespace, String path) { this(0, namespace, path); }

    protected static String[] splitObjectName(String s) {
        String[] r = new String[]{"minecraft", s};
        int i = s.indexOf(':');
        if (i >= 0) {
            r[1] = s.substring(i + 1);
            if (i > 1) r[0] = s.substring(0, i);
        }
        return r;
    }
    public String getPath() { return path; }
    public String getNamespace() { return namespace; }
    public String toString() { return namespace + ":" + path; }
    public boolean equals(Object o) {
        if (this == o) return true;
        if (!(o instanceof ResourceLocation)) return false;
        ResourceLocation r = (ResourceLocation) o;
        return namespace.equals(r.namespace) && path.equals(r.path);
    }
    public int hashCode() { return 31 * namespace.hashCode() + path.hashCode(); }
    public int compareTo(ResourceLocation o) {
        int c = namespace.compareTo(o.namespace);
        return c != 0 ? c : path.compareTo(o.path);
    }
}

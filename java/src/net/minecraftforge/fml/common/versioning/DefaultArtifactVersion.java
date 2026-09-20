/* Forge 1.12.2 API, written from scratch for SlopCraft. Version ranges use Maven syntax ("[1.0,)", "[1.2]"). */
package net.minecraftforge.fml.common.versioning;

public class DefaultArtifactVersion implements ArtifactVersion {
    private final String label, version, range;
    public DefaultArtifactVersion(String versionString) { this(null, versionString); }
    public DefaultArtifactVersion(String label, String version) {
        this.label = label;
        String v = version == null ? "" : version.trim();
        if (v.startsWith("[") || v.startsWith("(")) { this.range = v; this.version = v; }
        else { this.range = null; this.version = v; }
    }
    public DefaultArtifactVersion(String label, boolean unbounded) { this(label, unbounded ? "" : "0"); }
    public String getLabel() { return label; }
    public String getVersionString() { return version; }
    public String getRangeString() { return range == null ? "any" : range; }
    public boolean containsVersion(ArtifactVersion source) {
        if (range == null || range.isEmpty() || source == null) return true;
        String r = range;
        boolean incLo = r.startsWith("["), incHi = r.endsWith("]");
        String body = r.substring(1, r.length() - 1);
        int comma = body.indexOf(',');
        String lo = comma < 0 ? body : body.substring(0, comma).trim(), hi = comma < 0 ? body : body.substring(comma + 1).trim();
        String v = source.getVersionString();
        if (!lo.isEmpty()) { int c = compareVersions(v, lo); if (c < 0 || (c == 0 && !incLo)) return false; }
        if (!hi.isEmpty()) { int c = compareVersions(v, hi); if (c > 0 || (c == 0 && !incHi)) return false; }
        return true;
    }
    public static int compareVersions(String a, String b) {
        String[] x = a.split("[.\\-]"), y = b.split("[.\\-]");
        for (int i = 0; i < Math.max(x.length, y.length); i++) {
            String p = i < x.length ? x[i] : "0", q = i < y.length ? y[i] : "0";
            int c;
            try { c = Long.compare(Long.parseLong(p), Long.parseLong(q)); } catch (NumberFormatException e) { c = p.compareTo(q); }
            if (c != 0) return c;
        }
        return 0;
    }
    public int compareTo(ArtifactVersion o) { return compareVersions(version, o.getVersionString()); }
    public String toString() { return label == null ? version : label + (range == null ? "@" + version : range); }
}

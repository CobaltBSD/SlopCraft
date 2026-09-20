/* log4j 2 Level API subset, written from scratch for SlopCraft. */
package org.apache.logging.log4j;

public final class Level implements Comparable<Level> {
    public static final Level OFF = new Level("OFF", 0), FATAL = new Level("FATAL", 100), ERROR = new Level("ERROR", 200),
        WARN = new Level("WARN", 300), INFO = new Level("INFO", 400), DEBUG = new Level("DEBUG", 500),
        TRACE = new Level("TRACE", 600), ALL = new Level("ALL", Integer.MAX_VALUE);
    private final String name;
    private final int level;
    private Level(String name, int level) { this.name = name; this.level = level; }
    public int intLevel() { return level; }
    public String name() { return name; }
    public boolean isMoreSpecificThan(Level l) { return level <= l.level; }
    public boolean isLessSpecificThan(Level l) { return level >= l.level; }
    public int compareTo(Level o) { return Integer.compare(level, o.level); }
    public String toString() { return name; }
    public static Level valueOf(String n) { return toLevel(n, null); }
    public static Level toLevel(String n) { return toLevel(n, DEBUG); }
    public static Level toLevel(String n, Level def) {
        if (n == null) return def;
        for (Level l : new Level[]{OFF, FATAL, ERROR, WARN, INFO, DEBUG, TRACE, ALL}) if (l.name.equalsIgnoreCase(n)) return l;
        return def;
    }
}

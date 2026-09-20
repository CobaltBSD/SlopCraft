/* log4j 2 LogManager API subset, written from scratch for SlopCraft. */
package org.apache.logging.log4j;

public class LogManager {
    private static final java.util.Map<String, Logger> LOGGERS = new java.util.HashMap<>();
    public static synchronized Logger getLogger(String name) { return LOGGERS.computeIfAbsent(name == null ? "" : name, slopcraft.forge.SCLogger::new); }
    public static Logger getLogger(Class<?> c) { return getLogger(c.getName()); }
    public static Logger getLogger(Object o) { return getLogger(o.getClass()); }
    public static Logger getLogger() {
        StackTraceElement[] st = new Throwable().getStackTrace();
        return getLogger(st.length > 1 ? st[1].getClassName() : "");
    }
    public static Logger getFormatterLogger(String name) { return getLogger(name); }
    public static Logger getFormatterLogger(Class<?> c) { return getLogger(c); }
}

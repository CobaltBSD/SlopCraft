/* Forge 1.12.2 API, written from scratch for SlopCraft. */
package net.minecraftforge.fml.common;

import org.apache.logging.log4j.Level;
import org.apache.logging.log4j.LogManager;
import org.apache.logging.log4j.Logger;

public class FMLLog {
    public static final Logger log = LogManager.getLogger("FML");
    public static Logger getLogger() { return log; }
    public static void log(String target, Level level, String format, Object... data) { LogManager.getLogger(target).log(level, String.format(format, data)); }
    public static void log(Level level, String format, Object... data) { log.log(level, String.format(format, data)); }
    public static void log(Level level, Throwable ex, String format, Object... data) { log.log(level, String.format(format, data), ex); }
    public static void severe(String format, Object... data) { log(Level.ERROR, format, data); }
    public static void bigWarning(String format, Object... data) { log(Level.WARN, format, data); }
    public static void warning(String format, Object... data) { log(Level.WARN, format, data); }
    public static void info(String format, Object... data) { log(Level.INFO, format, data); }
    public static void fine(String format, Object... data) { log(Level.DEBUG, format, data); }
    public static void finer(String format, Object... data) { log(Level.TRACE, format, data); }
}

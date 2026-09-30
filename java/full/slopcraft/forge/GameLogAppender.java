/* GameLogAppender - where every log4j message in the JVM goes: into the game's own log, through Host.log.
 *
 * Mods log with LogManager.getLogger(MODID), with FMLLog, with the logger FMLPreInitializationEvent.getModLog
 * hands them, and Forge's own classes log the same way. All of those are real log4j loggers in the full shim, and
 * log4j's default configuration would send them to stderr at ERROR and nowhere else. LogSetup replaces the root
 * logger's appenders with this one, so a mod's "log.info(...)" comes out of the client exactly where the rest of
 * the game's log does, as "[modid] message", at the level it was logged at. */
package slopcraft.forge;

import org.apache.logging.log4j.Level;
import org.apache.logging.log4j.core.LogEvent;
import org.apache.logging.log4j.core.appender.AbstractAppender;

import java.io.PrintWriter;
import java.io.StringWriter;

final class GameLogAppender extends AbstractAppender {
    GameLogAppender() { super("SlopCraftGameLog", null, null, true); }

    @Override
    public void append(LogEvent event) {
        Level l = event.getLevel();
        int level = l.isMoreSpecificThan(Level.ERROR) ? 2 : l.isMoreSpecificThan(Level.WARN) ? 1 : 0;
        String name = event.getLoggerName();
        int dot = name == null ? -1 : name.lastIndexOf('.');
        String shortName = name == null || name.isEmpty() ? "root" : dot >= 0 ? name.substring(dot + 1) : name;
        StringBuilder b = new StringBuilder("[").append(shortName).append("] ")
            .append(event.getMessage() == null ? "" : event.getMessage().getFormattedMessage());
        Throwable t = event.getThrown();
        if (t != null) {
            StringWriter w = new StringWriter();
            t.printStackTrace(new PrintWriter(w));
            b.append('\n').append(w);
        }
        Host.log(level, b.toString());
    }
}

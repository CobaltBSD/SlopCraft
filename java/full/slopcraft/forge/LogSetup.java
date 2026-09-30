/* LogSetup - points the whole JVM's log4j at the game's log. Host calls install() once as the JVM starts, by
 * reflection, because the build without libraries has no log4j-core and no such class. */
package slopcraft.forge;

import org.apache.logging.log4j.Level;
import org.apache.logging.log4j.LogManager;
import org.apache.logging.log4j.core.LoggerContext;
import org.apache.logging.log4j.core.config.Configuration;
import org.apache.logging.log4j.core.config.LoggerConfig;

import java.util.ArrayList;

public final class LogSetup {
    private LogSetup() {}

    public static void install() {
        LoggerContext ctx = (LoggerContext) LogManager.getContext(false);
        Configuration config = ctx.getConfiguration();
        GameLogAppender appender = new GameLogAppender();
        appender.start();
        config.addAppender(appender);
        LoggerConfig root = config.getRootLogger();
        for (String n : new ArrayList<>(root.getAppenders().keySet())) root.removeAppender(n);
        root.addAppender(appender, Level.INFO, null);
        root.setLevel(Level.INFO);
        ctx.updateLoggers();
    }
}

/* SCLogger, for the shim built against the real libraries (java/full overrides java/src file for file).
 *
 * In the build without libraries, SCLogger IS the log4j Logger a mod gets: java/src carries a small copy of the
 * log4j API and this class implements it. Built against the real log4j, a mod's logger is a real log4j logger,
 * and what routes it into the game's log is GameLogAppender (installed by LogSetup when the JVM starts). This
 * class stays only so that anything in the layer that names it still links; it is a real log4j logger by name. */
package slopcraft.forge;

import org.apache.logging.log4j.LogManager;
import org.apache.logging.log4j.spi.ExtendedLogger;
import org.apache.logging.log4j.spi.ExtendedLoggerWrapper;

public final class SCLogger extends ExtendedLoggerWrapper {
    public SCLogger(String name) {
        super((ExtendedLogger) LogManager.getLogger(name), name, null);
    }
}

/* LogConfig - the JVM's log4j configuration: vanilla's log4j2.xml, with its log files under the game directory.
 *
 * Vanilla's configuration (log4j2.xml, on the class path in vanilla-resources.jar) writes logs/latest.log and its
 * rolled-over logs/<date>-<n>.log.gz relative to the working directory, which the launcher sets to the game
 * directory - so under a launcher the logs land in <gamedir>/logs, beside saves/ and config/. SlopCraft is given its
 * game directory as an argument and may be started from anywhere, so the relative name put a logs/ folder into
 * whatever directory the game happened to be started from. forge_jvm.c names this class as log4j's configuration
 * factory (log4j.configurationFactory) and passes the directory (slopcraft.gameDir): the same appenders (the
 * console, which is the game's own log, and the file), the same pattern and policies, the file at <gamedir>/logs. */
package slopcraft.forge;

import java.net.URI;

import org.apache.logging.log4j.Level;
import org.apache.logging.log4j.core.Filter;
import org.apache.logging.log4j.core.LoggerContext;
import org.apache.logging.log4j.core.config.Configuration;
import org.apache.logging.log4j.core.config.ConfigurationFactory;
import org.apache.logging.log4j.core.config.ConfigurationSource;
import org.apache.logging.log4j.core.config.builder.api.AppenderComponentBuilder;
import org.apache.logging.log4j.core.config.builder.api.ConfigurationBuilder;
import org.apache.logging.log4j.core.config.builder.api.ConfigurationBuilderFactory;
import org.apache.logging.log4j.core.config.builder.impl.BuiltConfiguration;

public final class LogConfig extends ConfigurationFactory {
    static final String PATTERN = "[%d{HH:mm:ss}] [%t/%level]: %msg%n";

    @Override protected String[] getSupportedTypes() { return new String[] {"*"}; }

    @Override public Configuration getConfiguration(LoggerContext ctx, ConfigurationSource source) { return build(ctx); }

    @Override public Configuration getConfiguration(LoggerContext ctx, String name, URI configLocation) { return build(ctx); }

    /** the game directory's logs folder, with forward slashes (a file pattern is not a Windows path) */
    static String dir() {
        String d = System.getProperty("slopcraft.gameDir");
        if (d == null || d.isEmpty()) d = ".";
        d = d.replace('\\', '/');
        while (d.length() > 1 && d.endsWith("/")) d = d.substring(0, d.length() - 1);
        return d + "/logs";
    }

    static Configuration build(LoggerContext ctx) {
        ConfigurationBuilder<BuiltConfiguration> b = ConfigurationBuilderFactory.newConfigurationBuilder();
        b.setConfigurationName("SlopCraft");
        b.setStatusLevel(Level.WARN);
        if (ctx != null) b.setLoggerContext(ctx);
        String logs = dir();
        // <RollingRandomAccessFile name="File" fileName="logs/latest.log" filePattern="logs/%d{yyyy-MM-dd}-%i.log.gz">
        AppenderComponentBuilder file = b.newAppender("File", "RollingRandomAccessFile")
            .addAttribute("fileName", logs + "/latest.log")
            .addAttribute("filePattern", logs + "/%d{yyyy-MM-dd}-%i.log.gz")
            .add(b.newLayout("PatternLayout").addAttribute("pattern", PATTERN))
            .addComponent(b.newComponent("Policies")
                .addComponent(b.newComponent("TimeBasedTriggeringPolicy"))
                .addComponent(b.newComponent("OnStartupTriggeringPolicy")));
        b.add(file);
        b.add(b.newAppender("SysOut", "Console").addAttribute("target", "SYSTEM_OUT")
            .add(b.newLayout("PatternLayout").addAttribute("pattern", PATTERN)));
        b.add(b.newRootLogger(Level.INFO)
            .add(b.newFilter("MarkerFilter", Filter.Result.DENY, Filter.Result.NEUTRAL).addAttribute("marker", "NETWORK_PACKETS"))
            .add(b.newAppenderRef("SysOut"))
            .add(b.newAppenderRef("File")));
        return b.build(false);
    }
}

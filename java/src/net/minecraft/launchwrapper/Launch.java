/* LegacyLauncher 1.12 API, written from scratch for SlopCraft: the launch's shared state. SlopCraft's game class
 * loader (LaunchClassLoader, which the JVM is started with as its system class loader) sets classLoader; the
 * blackboard is the map tweakers and coremods leave things on for each other, as FML's own code does ("fml.deobfuscatedEnvironment"
 * is false: the game runs under SRG names, as a released client does). */
package net.minecraft.launchwrapper;

import java.io.File;
import java.util.HashMap;
import java.util.Map;

public class Launch {
    public static File minecraftHome;
    public static File assetsDir;
    public static Map<String, Object> blackboard = new HashMap<>();
    public static LaunchClassLoader classLoader;

    static {
        blackboard.put("fml.deobfuscatedEnvironment", Boolean.FALSE);
        blackboard.put("Tweaks", new java.util.ArrayList<Object>());
        blackboard.put("TweakClasses", new java.util.ArrayList<String>());
        blackboard.put("ArgumentList", new java.util.ArrayList<String>());
    }

    public static void main(String[] args) {
        throw new UnsupportedOperationException("SlopCraft starts the game itself; Launch.main is not an entry point");
    }
}

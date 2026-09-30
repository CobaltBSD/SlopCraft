/* LegacyLauncher 1.12 API, written from scratch for SlopCraft: a launch tweaker (a jar's TweakClass). */
package net.minecraft.launchwrapper;

import java.io.File;
import java.util.List;

public interface ITweaker {
    void acceptOptions(List<String> args, File gameDir, File assetsDir, String profile);
    void injectIntoClassLoader(LaunchClassLoader classLoader);
    String getLaunchTarget();
    String[] getLaunchArguments();
}

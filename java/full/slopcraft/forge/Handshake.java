/* Handshake - the Forge mods' part of FML's handshake (src/net_fml.c runs FMLHandshakeServerState and
 * FMLHandshakeClientState on the FML|HS channel; src/forge/forge_fml.inc reaches this class). [fgmisc]
 *
 *   modList          the active mods' ids and versions, as FMLHandshakeMessage.ModList(Loader.getActiveModList())
 *                    carries them (the engine puts FML's own containers and the Lua mods beside them)
 *   check            FMLNetworkHandler.checkModList: each mod's NetworkModHolder against the other side's list (a
 *                    @NetworkCheckHandler, "*", a version range, or the mod's own version); null, or FML's
 *                    "Server Mod rejections:" text
 *   vanillaAccepted  NetworkRegistry.isVanillaAccepted: whether a peer without FML's marker may connect
 *   required         NetworkRegistry.getRequiredMods: the mods that refuse one, for the log */
package slopcraft.forge;

import java.util.ArrayList;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;

import net.minecraftforge.fml.common.Loader;
import net.minecraftforge.fml.common.ModContainer;
import net.minecraftforge.fml.common.network.NetworkRegistry;
import net.minecraftforge.fml.common.network.internal.FMLNetworkHandler;
import net.minecraftforge.fml.relauncher.Side;

public final class Handshake {
    private Handshake() {}

    /** "modid\tversion" for each active Forge mod */
    public static String[] modList() {
        List<String> l = new ArrayList<>();
        try {
            for (ModContainer m : Loader.instance().getActiveModList()) l.add(m.getModId() + "\t" + m.getVersion());
        } catch (Throwable t) {
            Host.log(1, "forge: the mod list for FML's handshake: " + t);
        }
        return l.toArray(new String[0]);
    }

    /** FMLNetworkHandler.checkModList(the other side's list, the side it came from) */
    public static String check(String[] ids, String[] versions, boolean fromClient) {
        try {
            Map<String, String> m = new LinkedHashMap<>();
            for (int i = 0; i < ids.length && i < versions.length; i++) m.put(ids[i], versions[i]);
            return FMLNetworkHandler.checkModList(m, fromClient ? Side.CLIENT : Side.SERVER);
        } catch (Throwable t) {
            Host.log(1, "forge: FML's mod list check failed: " + t);
            Host.logThrowable(t);
            return null;
        }
    }

    public static boolean vanillaAccepted(boolean fromClient) {
        try { return NetworkRegistry.INSTANCE.isVanillaAccepted(fromClient ? Side.CLIENT : Side.SERVER); }
        catch (Throwable t) { return true; }
    }

    public static String required(boolean fromClient) {
        try { return String.join(", ", NetworkRegistry.INSTANCE.getRequiredMods(fromClient ? Side.CLIENT : Side.SERVER)); }
        catch (Throwable t) { return ""; }
    }
}

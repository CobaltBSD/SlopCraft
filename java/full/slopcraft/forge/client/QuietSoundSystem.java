/* QuietSoundSystem - paulscode's SoundSystem, for a mod that drives it directly (IndustrialCraft's machine loops and
 * tool sounds), played through the engine's own mixer (src/sound.c sound_play_file): a source is the sound file its
 * URL names ("mcsounddomain:ic2:sounds/machines/macerator.ogg", as vanilla's SoundManager makes them), and play,
 * stop, pause, the position, volume and pitch are the engine channel's. Made without running SoundSystem's
 * constructor, which would start paulscode's threads and look for a library. */
package slopcraft.forge.client;

import java.net.URL;
import java.util.Map;
import java.util.concurrent.ConcurrentHashMap;

import paulscode.sound.SoundSystem;

public class QuietSoundSystem extends SoundSystem {
    /** SoundCategory.BLOCKS: what a machine sounds as */
    private static final int CATEGORY = 4;

    private static final class Src {
        String ns, path;
        boolean loop, attenuate;
        float x, y, z, volume = 1.0F, pitch = 1.0F;
        int handle;
    }

    private Map<String, Src> sources = new ConcurrentHashMap<>();
    private int next;

    /** an instance, its constructor skipped (and its own map made by hand, since that skips its initialiser) */
    public static QuietSoundSystem make() {
        QuietSoundSystem s = slopcraft.forge.Reflect.allocate(QuietSoundSystem.class);
        try {
            java.lang.reflect.Field fl = QuietSoundSystem.class.getDeclaredField("sources");
            slopcraft.forge.Reflect.setField(fl, s, new ConcurrentHashMap<>());
        } catch (ReflectiveOperationException e) {
            throw new IllegalStateException(e);
        }
        return s;
    }

    private QuietSoundSystem() { super(); }

    /** "mcsounddomain:ic2:sounds/x.ogg" (or any "...ns:path") -> the source's file */
    private static boolean file(URL url, String identifier, Src s) {
        String u = url != null ? url.toString() : identifier;
        if (u == null) return false;
        if (u.startsWith("mcsounddomain:")) u = u.substring(14);
        int c = u.indexOf(':');
        s.ns = c > 0 ? u.substring(0, c) : "minecraft";
        s.path = c > 0 ? u.substring(c + 1) : u;
        return !s.path.isEmpty();
    }

    private void start(Src s) {
        if (s.handle != 0 && slopcraft.forge.Engine.soundPlaying(s.handle)) return;
        s.handle = slopcraft.forge.Engine.soundFile(s.ns, s.path, CATEGORY, s.x, s.y, s.z, s.volume, s.pitch, s.attenuate, s.loop);
    }

    @Override public void newSource(boolean priority, String sourcename, URL url, String identifier, boolean toLoop, float x, float y,
                                    float z, int attmodel, float distOrRoll) {
        if (sourcename == null) return;
        Src s = new Src();
        if (!file(url, identifier, s)) return;
        s.loop = toLoop;
        s.x = x; s.y = y; s.z = z;
        s.attenuate = attmodel != 0;
        Src old = sources.put(sourcename, s);
        if (old != null) slopcraft.forge.Engine.soundStop(old.handle);
    }

    @Override public String quickPlay(boolean priority, URL url, String identifier, boolean toLoop, float x, float y, float z,
                                      int attmodel, float distOrRoll) {
        String name = "sc_quick" + (next++);
        newSource(priority, name, url, identifier, toLoop, x, y, z, attmodel, distOrRoll);
        Src s = sources.get(name);
        if (s != null) {
            start(s);
            if (!toLoop) sources.remove(name);   // a one-shot plays out on its own
        }
        return name;
    }

    @Override public void play(String sourcename) { Src s = sourcename == null ? null : sources.get(sourcename); if (s != null) start(s); }

    @Override public void stop(String sourcename) {
        Src s = sourcename == null ? null : sources.get(sourcename);
        if (s != null) { slopcraft.forge.Engine.soundStop(s.handle); s.handle = 0; }
    }

    @Override public void pause(String sourcename) { stop(sourcename); }

    @Override public boolean playing(String sourcename) {
        Src s = sourcename == null ? null : sources.get(sourcename);
        return s != null && slopcraft.forge.Engine.soundPlaying(s.handle);
    }

    @Override public void removeSource(String sourcename) {
        Src s = sourcename == null ? null : sources.remove(sourcename);
        if (s != null) slopcraft.forge.Engine.soundStop(s.handle);
    }

    @Override public void activate(String sourcename) {}
    @Override public void cull(String sourcename) {}

    private void update(Src s) { if (s.handle != 0) slopcraft.forge.Engine.soundUpdate(s.handle, s.x, s.y, s.z, s.volume, s.pitch); }

    @Override public void setPitch(String sourcename, float pitch) {
        Src s = sourcename == null ? null : sources.get(sourcename);
        if (s != null) { s.pitch = pitch; update(s); }
    }

    @Override public void setPosition(String sourcename, float x, float y, float z) {
        Src s = sourcename == null ? null : sources.get(sourcename);
        if (s != null) { s.x = x; s.y = y; s.z = z; update(s); }
    }

    @Override public void setVolume(String sourcename, float value) {
        Src s = sourcename == null ? null : sources.get(sourcename);
        if (s != null) { s.volume = value; update(s); }
    }

    @Override public float getVolume(String sourcename) {
        Src s = sourcename == null ? null : sources.get(sourcename);
        return s == null ? 0.0F : s.volume;
    }
}

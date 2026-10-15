/* Forge 1.12.2 API, written from scratch for SlopCraft: FML's ProgressManager, whose bars FML's SplashProgress draws
 * on the loading screen. Here the client draws them (src/gui_splash.c): every push, step and pop is passed to it
 * through Native.progress, on the thread that made it (the client shows the bars of its own thread only).
 *
 * One deliberate difference: FML throws for a step too many or a pop of an unfinished bar, which here would turn
 * a bar that only miscounts into a mod that fails to load, so the count is clamped and the pop allowed. */
package net.minecraftforge.fml.common;

import java.util.Iterator;
import java.util.List;
import java.util.concurrent.CopyOnWriteArrayList;

public class ProgressManager {
    private static final List<ProgressBar> bars = new CopyOnWriteArrayList<ProgressBar>();
    private static volatile boolean linked = true;   // Native.progress is there (it is not in a plain JVM, the tests')

    private static int toClient(int op, int bar, String text, int steps) {
        if (!linked) return 0;
        try { return slopcraft.forge.Native.progress(op, bar, text, steps); }
        catch (UnsatisfiedLinkError e) { linked = false; return 0; }
    }

    public static ProgressBar push(String title, int steps) { return push(title, steps, false); }

    public static ProgressBar push(String title, int steps, boolean timeEachStep) {
        ProgressBar bar = new ProgressBar(title, steps);
        bars.add(bar);
        if (timeEachStep) bar.timeEachStep();
        bar.handle = toClient(0, 0, title, steps);
        return bar;
    }

    public static boolean isDisplayVSyncForced() { return false; }

    public static void pop(ProgressBar bar) {
        if (!bars.remove(bar)) return;
        toClient(2, bar.handle, null, 0);
    }

    /** Internal use only (SplashProgress's). */
    public static Iterator<ProgressBar> barIterator() { return bars.iterator(); }

    public static class ProgressBar {
        private final String title;
        private final int steps;
        private volatile int step = 0;
        private volatile String message = "";
        private boolean timeEachStep = false;
        int handle;

        ProgressBar(String title, int steps) { this.title = title; this.steps = steps; }

        public void step(Class<?> classToName, String... extra) {
            StringBuilder b = new StringBuilder(classToName.getSimpleName());
            for (String e : extra) b.append(' ').append(e);
            step(b.toString());
        }

        public void step(String message) {
            if (step < steps) step++;
            // FMLCommonHandler.stripSpecialChars: no formatting codes on the loading screen
            this.message = message == null ? "" : message.replaceAll("§.", "");
            toClient(1, handle, this.message, 0);
        }

        public String getTitle() { return title; }
        public int getSteps() { return steps; }
        public int getStep() { return step; }
        public String getMessage() { return message; }
        public void timeEachStep() { this.timeEachStep = true; }
    }
}

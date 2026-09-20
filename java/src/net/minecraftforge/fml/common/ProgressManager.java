/* Forge 1.12.2 API, written from scratch for SlopCraft (progress bars are only logged). */
package net.minecraftforge.fml.common;

public class ProgressManager {
    public static ProgressBar push(String title, int steps) { return new ProgressBar(title, steps); }
    public static ProgressBar push(String title, int steps, boolean timeEachStep) { return new ProgressBar(title, steps); }
    public static void pop(ProgressBar bar) {}
    public static class ProgressBar {
        private final String title; private final int steps; private int step; private String message = "";
        ProgressBar(String title, int steps) { this.title = title; this.steps = steps; }
        public void step(Class<?> c, String... extra) { step(c.getSimpleName()); }
        public void step(String message) { step++; this.message = message; }
        public String getTitle() { return title; }
        public String getMessage() { return message; }
        public int getStep() { return step; }
        public int getSteps() { return steps; }
    }
}

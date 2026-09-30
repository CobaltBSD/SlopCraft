/* org.lwjgl.input.Mouse - the Forge layer's stand-in for LWJGL 2's. The engine owns the window and the mouse, and the
 * real class throws until Mouse.create() has run against a Display. The position and the buttons held are the
 * engine's (in LWJGL's window pixels, the origin at the bottom left); the event is the one slopcraft.forge.Guis is
 * handing a mod's screen (sc_event) - GuiScreen.handleMouseInput and GuiSlot.handleMouseInput read it as vanilla's
 * do. There is no queue of its own to read: next() is always false, as the engine delivers every event itself.
 * Keyboard.java is its generated companion (java/tools/gen_lwjgl_input.py). */
package org.lwjgl.input;

public class Mouse {
    public static final int EVENT_SIZE = 22;

    private static int eventButton = -1, eventX, eventY, eventDX, eventDY, eventWheel;
    private static boolean eventState;
    private static long eventNanos;
    private static int lastX, lastY, dWheel;
    private static boolean grabbed, clip = true;

    /** {x, y, buttons held (bit per button), display width, display height}: y from the bottom, as LWJGL's */
    private static int[] state() {
        int[] s = slopcraft.forge.Engine.mouse();
        return s != null && s.length >= 5 ? s : new int[] {0, 0, 0, 1, 1};
    }

    /** slopcraft.forge.Guis: the event a mod's screen is being handed, in LWJGL's window pixels. button -1 is a
     *  move (a drag, while one is held) or the wheel. */
    public static void sc_event(int button, boolean down, int x, int y, int wheel) {
        eventDX = x - eventX;
        eventDY = y - eventY;
        eventButton = button;
        eventState = down;
        eventX = x;
        eventY = y;
        eventWheel = wheel;
        dWheel += wheel;
        eventNanos = System.nanoTime();
    }

    public static Cursor getNativeCursor() { return null; }
    public static Cursor setNativeCursor(Cursor cursor) throws org.lwjgl.LWJGLException { return null; }
    public static boolean isClipMouseCoordinatesToWindow() { return clip; }
    public static void setClipMouseCoordinatesToWindow(boolean c) { clip = c; }
    public static void setCursorPosition(int newX, int newY) {}
    public static void create() throws org.lwjgl.LWJGLException {}
    public static boolean isCreated() { return true; }
    public static void destroy() {}
    public static void poll() {}
    public static boolean isButtonDown(int button) { return button >= 0 && button < 32 && (state()[2] & 1 << button) != 0; }
    public static String getButtonName(int button) { return button >= 0 && button < 16 ? "BUTTON" + button : null; }
    public static int getButtonIndex(String name) {
        if (name == null || !name.startsWith("BUTTON")) return -1;
        try { int b = Integer.parseInt(name.substring(6)); return b < 16 ? b : -1; } catch (NumberFormatException e) { return -1; }
    }
    public static boolean next() { return false; }
    public static int getEventButton() { return eventButton; }
    public static boolean getEventButtonState() { return eventState; }
    public static int getEventDX() { return eventDX; }
    public static int getEventDY() { return eventDY; }
    public static int getEventX() { return eventX; }
    public static int getEventY() { return eventY; }
    public static int getEventDWheel() { return eventWheel; }
    public static long getEventNanoseconds() { return eventNanos; }
    public static int getX() { return state()[0]; }
    public static int getY() { return state()[1]; }
    public static int getDX() { int x = getX(), d = x - lastX; lastX = x; return d; }
    public static int getDY() { int y = getY(), d = y - lastY; lastY = y; return d; }
    public static int getDWheel() { int d = dWheel; dWheel = 0; return d; }
    public static int getButtonCount() { return 3; }
    public static boolean hasWheel() { return true; }
    public static boolean isGrabbed() { return grabbed; }
    public static void setGrabbed(boolean grab) { grabbed = grab; }
    public static void updateCursor() {}
    public static boolean isInsideWindow() {
        int[] s = state();
        return s[0] >= 0 && s[1] >= 0 && s[0] < s[3] && s[1] < s[4];
    }
}

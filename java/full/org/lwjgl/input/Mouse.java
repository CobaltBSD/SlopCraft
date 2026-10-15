/* org.lwjgl.input.Mouse - the Forge layer's stand-in for LWJGL 2's. The engine owns the window and the mouse, and the
 * real class throws until Mouse.create() has run against a Display. The position and the buttons held are the
 * engine's (in LWJGL's window pixels, the origin at the bottom left).
 *
 * The event queue is filled as LWJGL fills it [fgmisc]: the frame's button and wheel events arrive together (sc_push,
 * the engine's Display.update: src/forge/forge_fml.inc), and a move event when the pointer moved; the engine then takes
 * each in turn as it handles it (sc_take: Minecraft's while (Mouse.next())), which makes it the current event a
 * MouseEvent or InputEvent.MouseInputEvent handler reads, and a mod's own next() takes the next one before the engine
 * does, as under LWJGL. slopcraft.forge.Guis also sets the event it hands a mod's screen (sc_event: GuiScreen.
 * handleMouseInput). setCursorPosition moves the pointer, setGrabbed takes or lets go of it.
 * Keyboard.java is its generated companion (java/tools/gen_lwjgl_input.py). */
package org.lwjgl.input;

public class Mouse {
    public static final int EVENT_SIZE = 22;

    private static int eventButton = -1, eventX, eventY, eventDX, eventDY, eventWheel;
    private static boolean eventState;
    private static long eventNanos;
    private static int lastX, lastY, dWheel;
    private static boolean clip = true;

    /* the queue: LWJGL's mouse buffer holds BUFFER_SIZE events; each has the engine's number for it */
    private static final int BUFFER_SIZE = 50;
    private static final int[] qButton = new int[BUFFER_SIZE], qX = new int[BUFFER_SIZE], qY = new int[BUFFER_SIZE],
                               qDX = new int[BUFFER_SIZE], qDY = new int[BUFFER_SIZE], qWheel = new int[BUFFER_SIZE],
                               qSeq = new int[BUFFER_SIZE];
    private static final boolean[] qState = new boolean[BUFFER_SIZE];
    private static final long[] qNanos = new long[BUFFER_SIZE];
    private static int qHead, qCount, queuedX, queuedY;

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
        eventNanos = System.nanoTime();
    }

    /** the engine: a mouse event arrived (seq: its number among the frame's events) at (x, y), LWJGL's pixels; button
     *  -1 with wheel 0 is a move. false when the buffer is full (LWJGL drops it too) */
    public static synchronized boolean sc_push(int seq, int button, boolean down, int x, int y, int wheel) {
        if (qCount == BUFFER_SIZE) return false;
        int i = (qHead + qCount++) % BUFFER_SIZE;
        qButton[i] = button; qState[i] = down; qX[i] = x; qY[i] = y; qDX[i] = x - queuedX; qDY[i] = y - queuedY;
        qWheel[i] = wheel; qNanos[i] = System.nanoTime(); qSeq[i] = seq;
        queuedX = x;
        queuedY = y;
        if (wheel != 0) dWheel += wheel;
        return true;
    }

    private static void pop() {
        eventButton = qButton[qHead]; eventState = qState[qHead]; eventX = qX[qHead]; eventY = qY[qHead];
        eventDX = qDX[qHead]; eventDY = qDY[qHead]; eventWheel = qWheel[qHead]; eventNanos = qNanos[qHead];
        qHead = (qHead + 1) % BUFFER_SIZE;
        qCount--;
    }

    /** the engine handles its event seq: what is still queued up to it is read in turn, so the last read is the
     *  current event; false when a mod's own next() read seq already */
    public static synchronized boolean sc_take(int seq) {
        boolean found = false;
        while (qCount > 0 && qSeq[qHead] <= seq) { found |= qSeq[qHead] == seq; pop(); }
        return found;
    }

    public static Cursor getNativeCursor() { return null; }
    public static Cursor setNativeCursor(Cursor cursor) throws org.lwjgl.LWJGLException { return null; }
    public static boolean isClipMouseCoordinatesToWindow() { return clip; }
    public static void setClipMouseCoordinatesToWindow(boolean c) { clip = c; }
    /** LWJGL's: the pointer to (x, y) of the window, from its bottom left (the engine's platform moves it) */
    public static void setCursorPosition(int newX, int newY) {
        slopcraft.forge.Fml.mouseSet(newX, newY);
        lastX = newX;
        lastY = newY;
    }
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
    public static synchronized boolean next() {
        if (qCount == 0) return false;
        pop();
        return true;
    }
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
    /** whether the engine has the pointer (the game in focus, or a mod's setGrabbed) */
    public static boolean isGrabbed() { return slopcraft.forge.Fml.mouseGrabbed(); }
    /** LWJGL's: the cursor hidden and held (the engine's platform grab), or let go */
    public static void setGrabbed(boolean grab) { slopcraft.forge.Fml.mouseGrab(grab); }
    public static void updateCursor() {}
    public static boolean isInsideWindow() {
        int[] s = state();
        return s[0] >= 0 && s[1] >= 0 && s[0] < s[3] && s[1] < s[4];
    }
}

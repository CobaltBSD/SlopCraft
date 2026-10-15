/* org.lwjgl.input.Keyboard - the Forge layer's stand-in for LWJGL 2's, written by java/tools/gen_lwjgl_input.py
 * (do not edit by hand). The engine owns the window and the keyboard: the keys held are the engine's (its key codes
 * are LWJGL's). The event queue is filled as LWJGL fills it: the frame's key events arrive together (sc_push, the
 * engine's Display.update: src/forge/forge_fml.inc), a key's character joins its key event (sc_char), repeats only
 * while enableRepeatEvents is on; the engine then takes each in turn as it handles it (sc_take: Minecraft's
 * while (Keyboard.next())), which makes it the current event, and a mod's own next() takes the next one before the
 * engine does, as under LWJGL. slopcraft.forge.Guis also sets the event it hands a screen (sc_event). [fgmisc] */
package org.lwjgl.input;

public class Keyboard {
    public static final int EVENT_SIZE = 18;
    public static final int CHAR_NONE = 0;
    public static final int KEYBOARD_SIZE = 256;
    public static final int KEY_NONE = 0;
    public static final int KEY_ESCAPE = 1;
    public static final int KEY_1 = 2;
    public static final int KEY_2 = 3;
    public static final int KEY_3 = 4;
    public static final int KEY_4 = 5;
    public static final int KEY_5 = 6;
    public static final int KEY_6 = 7;
    public static final int KEY_7 = 8;
    public static final int KEY_8 = 9;
    public static final int KEY_9 = 10;
    public static final int KEY_0 = 11;
    public static final int KEY_MINUS = 12;
    public static final int KEY_EQUALS = 13;
    public static final int KEY_BACK = 14;
    public static final int KEY_TAB = 15;
    public static final int KEY_Q = 16;
    public static final int KEY_W = 17;
    public static final int KEY_E = 18;
    public static final int KEY_R = 19;
    public static final int KEY_T = 20;
    public static final int KEY_Y = 21;
    public static final int KEY_U = 22;
    public static final int KEY_I = 23;
    public static final int KEY_O = 24;
    public static final int KEY_P = 25;
    public static final int KEY_LBRACKET = 26;
    public static final int KEY_RBRACKET = 27;
    public static final int KEY_RETURN = 28;
    public static final int KEY_LCONTROL = 29;
    public static final int KEY_A = 30;
    public static final int KEY_S = 31;
    public static final int KEY_D = 32;
    public static final int KEY_F = 33;
    public static final int KEY_G = 34;
    public static final int KEY_H = 35;
    public static final int KEY_J = 36;
    public static final int KEY_K = 37;
    public static final int KEY_L = 38;
    public static final int KEY_SEMICOLON = 39;
    public static final int KEY_APOSTROPHE = 40;
    public static final int KEY_GRAVE = 41;
    public static final int KEY_LSHIFT = 42;
    public static final int KEY_BACKSLASH = 43;
    public static final int KEY_Z = 44;
    public static final int KEY_X = 45;
    public static final int KEY_C = 46;
    public static final int KEY_V = 47;
    public static final int KEY_B = 48;
    public static final int KEY_N = 49;
    public static final int KEY_M = 50;
    public static final int KEY_COMMA = 51;
    public static final int KEY_PERIOD = 52;
    public static final int KEY_SLASH = 53;
    public static final int KEY_RSHIFT = 54;
    public static final int KEY_MULTIPLY = 55;
    public static final int KEY_LMENU = 56;
    public static final int KEY_SPACE = 57;
    public static final int KEY_CAPITAL = 58;
    public static final int KEY_F1 = 59;
    public static final int KEY_F2 = 60;
    public static final int KEY_F3 = 61;
    public static final int KEY_F4 = 62;
    public static final int KEY_F5 = 63;
    public static final int KEY_F6 = 64;
    public static final int KEY_F7 = 65;
    public static final int KEY_F8 = 66;
    public static final int KEY_F9 = 67;
    public static final int KEY_F10 = 68;
    public static final int KEY_NUMLOCK = 69;
    public static final int KEY_SCROLL = 70;
    public static final int KEY_NUMPAD7 = 71;
    public static final int KEY_NUMPAD8 = 72;
    public static final int KEY_NUMPAD9 = 73;
    public static final int KEY_SUBTRACT = 74;
    public static final int KEY_NUMPAD4 = 75;
    public static final int KEY_NUMPAD5 = 76;
    public static final int KEY_NUMPAD6 = 77;
    public static final int KEY_ADD = 78;
    public static final int KEY_NUMPAD1 = 79;
    public static final int KEY_NUMPAD2 = 80;
    public static final int KEY_NUMPAD3 = 81;
    public static final int KEY_NUMPAD0 = 82;
    public static final int KEY_DECIMAL = 83;
    public static final int KEY_F11 = 87;
    public static final int KEY_F12 = 88;
    public static final int KEY_F13 = 100;
    public static final int KEY_F14 = 101;
    public static final int KEY_F15 = 102;
    public static final int KEY_F16 = 103;
    public static final int KEY_F17 = 104;
    public static final int KEY_F18 = 105;
    public static final int KEY_KANA = 112;
    public static final int KEY_F19 = 113;
    public static final int KEY_CONVERT = 121;
    public static final int KEY_NOCONVERT = 123;
    public static final int KEY_YEN = 125;
    public static final int KEY_NUMPADEQUALS = 141;
    public static final int KEY_CIRCUMFLEX = 144;
    public static final int KEY_AT = 145;
    public static final int KEY_COLON = 146;
    public static final int KEY_UNDERLINE = 147;
    public static final int KEY_KANJI = 148;
    public static final int KEY_STOP = 149;
    public static final int KEY_AX = 150;
    public static final int KEY_UNLABELED = 151;
    public static final int KEY_NUMPADENTER = 156;
    public static final int KEY_RCONTROL = 157;
    public static final int KEY_SECTION = 167;
    public static final int KEY_NUMPADCOMMA = 179;
    public static final int KEY_DIVIDE = 181;
    public static final int KEY_SYSRQ = 183;
    public static final int KEY_RMENU = 184;
    public static final int KEY_FUNCTION = 196;
    public static final int KEY_PAUSE = 197;
    public static final int KEY_HOME = 199;
    public static final int KEY_UP = 200;
    public static final int KEY_PRIOR = 201;
    public static final int KEY_LEFT = 203;
    public static final int KEY_RIGHT = 205;
    public static final int KEY_END = 207;
    public static final int KEY_DOWN = 208;
    public static final int KEY_NEXT = 209;
    public static final int KEY_INSERT = 210;
    public static final int KEY_DELETE = 211;
    public static final int KEY_CLEAR = 218;
    public static final int KEY_LMETA = 219;
    public static final int KEY_LWIN = 219;
    public static final int KEY_RMETA = 220;
    public static final int KEY_RWIN = 220;
    public static final int KEY_APPS = 221;
    public static final int KEY_POWER = 222;
    public static final int KEY_SLEEP = 223;

    private static final String[] NAMES = new String[KEYBOARD_SIZE];
    private static final java.util.Map<String, Integer> INDEX = new java.util.HashMap<>();
    static {
        name(0, "NONE");
        name(1, "ESCAPE");
        name(2, "1");
        name(3, "2");
        name(4, "3");
        name(5, "4");
        name(6, "5");
        name(7, "6");
        name(8, "7");
        name(9, "8");
        name(10, "9");
        name(11, "0");
        name(12, "MINUS");
        name(13, "EQUALS");
        name(14, "BACK");
        name(15, "TAB");
        name(16, "Q");
        name(17, "W");
        name(18, "E");
        name(19, "R");
        name(20, "T");
        name(21, "Y");
        name(22, "U");
        name(23, "I");
        name(24, "O");
        name(25, "P");
        name(26, "LBRACKET");
        name(27, "RBRACKET");
        name(28, "RETURN");
        name(29, "LCONTROL");
        name(30, "A");
        name(31, "S");
        name(32, "D");
        name(33, "F");
        name(34, "G");
        name(35, "H");
        name(36, "J");
        name(37, "K");
        name(38, "L");
        name(39, "SEMICOLON");
        name(40, "APOSTROPHE");
        name(41, "GRAVE");
        name(42, "LSHIFT");
        name(43, "BACKSLASH");
        name(44, "Z");
        name(45, "X");
        name(46, "C");
        name(47, "V");
        name(48, "B");
        name(49, "N");
        name(50, "M");
        name(51, "COMMA");
        name(52, "PERIOD");
        name(53, "SLASH");
        name(54, "RSHIFT");
        name(55, "MULTIPLY");
        name(56, "LMENU");
        name(57, "SPACE");
        name(58, "CAPITAL");
        name(59, "F1");
        name(60, "F2");
        name(61, "F3");
        name(62, "F4");
        name(63, "F5");
        name(64, "F6");
        name(65, "F7");
        name(66, "F8");
        name(67, "F9");
        name(68, "F10");
        name(69, "NUMLOCK");
        name(70, "SCROLL");
        name(71, "NUMPAD7");
        name(72, "NUMPAD8");
        name(73, "NUMPAD9");
        name(74, "SUBTRACT");
        name(75, "NUMPAD4");
        name(76, "NUMPAD5");
        name(77, "NUMPAD6");
        name(78, "ADD");
        name(79, "NUMPAD1");
        name(80, "NUMPAD2");
        name(81, "NUMPAD3");
        name(82, "NUMPAD0");
        name(83, "DECIMAL");
        name(87, "F11");
        name(88, "F12");
        name(100, "F13");
        name(101, "F14");
        name(102, "F15");
        name(103, "F16");
        name(104, "F17");
        name(105, "F18");
        name(112, "KANA");
        name(113, "F19");
        name(121, "CONVERT");
        name(123, "NOCONVERT");
        name(125, "YEN");
        name(141, "NUMPADEQUALS");
        name(144, "CIRCUMFLEX");
        name(145, "AT");
        name(146, "COLON");
        name(147, "UNDERLINE");
        name(148, "KANJI");
        name(149, "STOP");
        name(150, "AX");
        name(151, "UNLABELED");
        name(156, "NUMPADENTER");
        name(157, "RCONTROL");
        name(167, "SECTION");
        name(179, "NUMPADCOMMA");
        name(181, "DIVIDE");
        name(183, "SYSRQ");
        name(184, "RMENU");
        name(196, "FUNCTION");
        name(197, "PAUSE");
        name(199, "HOME");
        name(200, "UP");
        name(201, "PRIOR");
        name(203, "LEFT");
        name(205, "RIGHT");
        name(207, "END");
        name(208, "DOWN");
        name(209, "NEXT");
        name(210, "INSERT");
        name(211, "DELETE");
        name(218, "CLEAR");
        name(219, "LMETA");
        name(219, "LWIN");
        name(220, "RMETA");
        name(220, "RWIN");
        name(221, "APPS");
        name(222, "POWER");
        name(223, "SLEEP");
    }
    private static void name(int k, String n) { if (NAMES[k] == null) NAMES[k] = n; INDEX.put(n, k); }

    private static char eventChar;
    private static int eventKey;
    private static boolean eventState, eventRepeat, repeat;
    private static long eventNanos;

    /* the queue: LWJGL's keyboard buffer holds BUFFER_SIZE events; each has the engine's number for it */
    private static final int BUFFER_SIZE = 50;
    private static final int[] qKey = new int[BUFFER_SIZE], qSeq = new int[BUFFER_SIZE];
    private static final char[] qChar = new char[BUFFER_SIZE];
    private static final boolean[] qState = new boolean[BUFFER_SIZE], qRepeat = new boolean[BUFFER_SIZE];
    private static final long[] qNanos = new long[BUFFER_SIZE];
    private static int qHead, qCount;
    private static boolean lastOpen;   /* the last event queued is a key press still without its character */

    /** slopcraft.forge.Guis: the key event a mod's screen is being handed */
    public static void sc_event(char c, int key, boolean down) {
        eventChar = c;
        eventKey = key;
        eventState = down;
        eventRepeat = false;
        eventNanos = System.nanoTime();
    }

    /** the engine: a key event arrived (seq: its number among the frame's events); false when it is not queued (a
     *  repeat while repeat events are off, or a full buffer, which LWJGL drops too) */
    public static synchronized boolean sc_push(int seq, int key, boolean down, boolean rep) {
        lastOpen = false;
        if (rep && !repeat) return false;
        if (qCount == BUFFER_SIZE) return false;
        int i = (qHead + qCount++) % BUFFER_SIZE;
        qKey[i] = key; qChar[i] = 0; qState[i] = down; qRepeat[i] = rep; qNanos[i] = System.nanoTime(); qSeq[i] = seq;
        lastOpen = down;
        return true;
    }

    /** the engine: a character typed - LWJGL's event carries a key and its character together, so it joins the key
     *  press just queued (true: it is read with that one), or is an event of its own (KEY_NONE) */
    public static synchronized boolean sc_char(int seq, char c) {
        if (lastOpen && qCount > 0) {
            qChar[(qHead + qCount - 1) % BUFFER_SIZE] = c;
            lastOpen = false;
            return true;
        }
        if (qCount == BUFFER_SIZE) return false;
        int i = (qHead + qCount++) % BUFFER_SIZE;
        qKey[i] = KEY_NONE; qChar[i] = c; qState[i] = true; qRepeat[i] = false; qNanos[i] = System.nanoTime(); qSeq[i] = seq;
        return false;
    }

    private static void pop() {
        eventKey = qKey[qHead]; eventChar = qChar[qHead]; eventState = qState[qHead]; eventRepeat = qRepeat[qHead];
        eventNanos = qNanos[qHead];
        qHead = (qHead + 1) % BUFFER_SIZE;
        qCount--;
    }

    /** the engine handles its event seq: what is still queued up to it is read in turn (Minecraft's loop reads every
     *  event), so the last read is the current event; false when a mod's own next() read seq already */
    public static synchronized boolean sc_take(int seq) {
        boolean found = false;
        while (qCount > 0 && qSeq[qHead] <= seq) { found |= qSeq[qHead] == seq; pop(); }
        return found;
    }

    /** the engine: whether its event seq is still queued, unread by a mod */
    public static synchronized boolean sc_queued(int seq) {
        for (int k = 0; k < qCount; k++) if (qSeq[(qHead + k) % BUFFER_SIZE] == seq) return true;
        return false;
    }

    public static void create() throws org.lwjgl.LWJGLException {}
    public static boolean isCreated() { return true; }
    public static void destroy() {}
    public static void poll() {}
    public static boolean isKeyDown(int key) { return key > 0 && key < KEYBOARD_SIZE && slopcraft.forge.NativeBridge.keyDown(key); }
    public static synchronized String getKeyName(int key) { return key >= 0 && key < KEYBOARD_SIZE ? NAMES[key] : null; }
    public static synchronized int getKeyIndex(String name) { Integer k = INDEX.get(name); return k == null ? KEY_NONE : k; }
    public static synchronized int getNumKeyboardEvents() { return qCount; }
    public static synchronized boolean next() {
        if (qCount == 0) return false;
        pop();
        return true;
    }
    public static void enableRepeatEvents(boolean enable) { repeat = enable; }
    public static boolean areRepeatEventsEnabled() { return repeat; }
    public static int getKeyCount() { return 133; }
    public static char getEventCharacter() { return eventChar; }
    public static int getEventKey() { return eventKey; }
    public static boolean getEventKeyState() { return eventState; }
    public static long getEventNanoseconds() { return eventNanos; }
    public static boolean isRepeatEvent() { return eventRepeat; }
}

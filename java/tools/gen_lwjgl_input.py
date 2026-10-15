#!/usr/bin/env python3
"""gen_lwjgl_input.py - writes java/full/org/lwjgl/input/Keyboard.java, the Forge layer's stand-in for LWJGL 2's
Keyboard.

A mod's screen asks LWJGL's Keyboard for the key being handled and for the keys held (GuiScreen.handleKeyboardInput,
Forge's config GUI, IndustrialCraft's sliders). In the layer the JVM has no window - the engine owns it - and the real
class throws until Keyboard.create() has run against a Display. The stand-in has every member the real one has (the
KEY_ constants with their values and names, so anything compiled against LWJGL links), reads the held keys from the
engine (the engine's key codes are LWJGL's), and reports the key event slopcraft.forge.Guis is dispatching.
java/full/org/lwjgl/input/Mouse.java is its hand-written companion.

Usage (from the project root; the output is checked in, so this only runs when LWJGL changes):
    javap -constants -cp libraries/org/lwjgl/lwjgl/lwjgl/2.9.4-nightly-20150209/lwjgl-2.9.4-nightly-20150209.jar \\
        org.lwjgl.input.Keyboard > build/tmp/keyboard.txt
    python3 java/tools/gen_lwjgl_input.py build/tmp/keyboard.txt java/full/org/lwjgl/input/Keyboard.java
"""
import re
import sys

SRC, DST = sys.argv[1], sys.argv[2]

keys = []
for line in open(SRC, encoding='utf-8'):
    m = re.match(r'\s*public static final int (KEY_\w+) = (-?\d+);', line)
    if m:
        keys.append((m.group(1), int(m.group(2))))
if len(keys) < 100:
    sys.exit('gen_lwjgl_input: only %d KEY_ constants in %s' % (len(keys), SRC))

out = []
w = out.append
w('/* org.lwjgl.input.Keyboard - the Forge layer\'s stand-in for LWJGL 2\'s, written by java/tools/gen_lwjgl_input.py')
w(' * (do not edit by hand). The engine owns the window and the keyboard: the keys held are the engine\'s (its key codes')
w(' * are LWJGL\'s). The event queue is filled as LWJGL fills it: the frame\'s key events arrive together (sc_push, the')
w(' * engine\'s Display.update: src/forge/forge_fml.inc), a key\'s character joins its key event (sc_char), repeats only')
w(' * while enableRepeatEvents is on; the engine then takes each in turn as it handles it (sc_take: Minecraft\'s')
w(' * while (Keyboard.next())), which makes it the current event, and a mod\'s own next() takes the next one before the')
w(' * engine does, as under LWJGL. slopcraft.forge.Guis also sets the event it hands a screen (sc_event). [fgmisc] */')
w('package org.lwjgl.input;')
w('')
w('public class Keyboard {')
w('    public static final int EVENT_SIZE = 18;')
w('    public static final int CHAR_NONE = 0;')
w('    public static final int KEYBOARD_SIZE = 256;')
for n, v in keys:
    w('    public static final int %s = %d;' % (n, v))
w('')
w('    private static final String[] NAMES = new String[KEYBOARD_SIZE];')
w('    private static final java.util.Map<String, Integer> INDEX = new java.util.HashMap<>();')
w('    static {')
for n, v in keys:
    if 0 <= v < 256:
        w('        name(%d, "%s");' % (v, n[4:]))
w('    }')
w('    private static void name(int k, String n) { if (NAMES[k] == null) NAMES[k] = n; INDEX.put(n, k); }')
w('')
w('    private static char eventChar;')
w('    private static int eventKey;')
w('    private static boolean eventState, eventRepeat, repeat;')
w('    private static long eventNanos;')
w('')
w('    /* the queue: LWJGL\'s keyboard buffer holds BUFFER_SIZE events; each has the engine\'s number for it */')
w('    private static final int BUFFER_SIZE = 50;')
w('    private static final int[] qKey = new int[BUFFER_SIZE], qSeq = new int[BUFFER_SIZE];')
w('    private static final char[] qChar = new char[BUFFER_SIZE];')
w('    private static final boolean[] qState = new boolean[BUFFER_SIZE], qRepeat = new boolean[BUFFER_SIZE];')
w('    private static final long[] qNanos = new long[BUFFER_SIZE];')
w('    private static int qHead, qCount;')
w('    private static boolean lastOpen;   /* the last event queued is a key press still without its character */')
w('')
w('    /** slopcraft.forge.Guis: the key event a mod\'s screen is being handed */')
w('    public static void sc_event(char c, int key, boolean down) {')
w('        eventChar = c;')
w('        eventKey = key;')
w('        eventState = down;')
w('        eventRepeat = false;')
w('        eventNanos = System.nanoTime();')
w('    }')
w('')
w('    /** the engine: a key event arrived (seq: its number among the frame\'s events); false when it is not queued (a')
w('     *  repeat while repeat events are off, or a full buffer, which LWJGL drops too) */')
w('    public static synchronized boolean sc_push(int seq, int key, boolean down, boolean rep) {')
w('        lastOpen = false;')
w('        if (rep && !repeat) return false;')
w('        if (qCount == BUFFER_SIZE) return false;')
w('        int i = (qHead + qCount++) % BUFFER_SIZE;')
w('        qKey[i] = key; qChar[i] = 0; qState[i] = down; qRepeat[i] = rep; qNanos[i] = System.nanoTime(); qSeq[i] = seq;')
w('        lastOpen = down;')
w('        return true;')
w('    }')
w('')
w('    /** the engine: a character typed - LWJGL\'s event carries a key and its character together, so it joins the key')
w('     *  press just queued (true: it is read with that one), or is an event of its own (KEY_NONE) */')
w('    public static synchronized boolean sc_char(int seq, char c) {')
w('        if (lastOpen && qCount > 0) {')
w('            qChar[(qHead + qCount - 1) % BUFFER_SIZE] = c;')
w('            lastOpen = false;')
w('            return true;')
w('        }')
w('        if (qCount == BUFFER_SIZE) return false;')
w('        int i = (qHead + qCount++) % BUFFER_SIZE;')
w('        qKey[i] = KEY_NONE; qChar[i] = c; qState[i] = true; qRepeat[i] = false; qNanos[i] = System.nanoTime(); qSeq[i] = seq;')
w('        return false;')
w('    }')
w('')
w('    private static void pop() {')
w('        eventKey = qKey[qHead]; eventChar = qChar[qHead]; eventState = qState[qHead]; eventRepeat = qRepeat[qHead];')
w('        eventNanos = qNanos[qHead];')
w('        qHead = (qHead + 1) % BUFFER_SIZE;')
w('        qCount--;')
w('    }')
w('')
w('    /** the engine handles its event seq: what is still queued up to it is read in turn (Minecraft\'s loop reads every')
w('     *  event), so the last read is the current event; false when a mod\'s own next() read seq already */')
w('    public static synchronized boolean sc_take(int seq) {')
w('        boolean found = false;')
w('        while (qCount > 0 && qSeq[qHead] <= seq) { found |= qSeq[qHead] == seq; pop(); }')
w('        return found;')
w('    }')
w('')
w('    /** the engine: whether its event seq is still queued, unread by a mod */')
w('    public static synchronized boolean sc_queued(int seq) {')
w('        for (int k = 0; k < qCount; k++) if (qSeq[(qHead + k) % BUFFER_SIZE] == seq) return true;')
w('        return false;')
w('    }')
w('')
w('    public static void create() throws org.lwjgl.LWJGLException {}')
w('    public static boolean isCreated() { return true; }')
w('    public static void destroy() {}')
w('    public static void poll() {}')
w('    public static boolean isKeyDown(int key) { return key > 0 && key < KEYBOARD_SIZE && slopcraft.forge.NativeBridge.keyDown(key); }')
w('    public static synchronized String getKeyName(int key) { return key >= 0 && key < KEYBOARD_SIZE ? NAMES[key] : null; }')
w('    public static synchronized int getKeyIndex(String name) { Integer k = INDEX.get(name); return k == null ? KEY_NONE : k; }')
w('    public static synchronized int getNumKeyboardEvents() { return qCount; }')
w('    public static synchronized boolean next() {')
w('        if (qCount == 0) return false;')
w('        pop();')
w('        return true;')
w('    }')
w('    public static void enableRepeatEvents(boolean enable) { repeat = enable; }')
w('    public static boolean areRepeatEventsEnabled() { return repeat; }')
w('    public static int getKeyCount() { return %d; }' % len(keys))
w('    public static char getEventCharacter() { return eventChar; }')
w('    public static int getEventKey() { return eventKey; }')
w('    public static boolean getEventKeyState() { return eventState; }')
w('    public static long getEventNanoseconds() { return eventNanos; }')
w('    public static boolean isRepeatEvent() { return eventRepeat; }')
w('}')

with open(DST, 'w', encoding='utf-8', newline='\n') as f:
    f.write('\n'.join(out) + '\n')
print('%s: %d keys' % (DST, len(keys)))

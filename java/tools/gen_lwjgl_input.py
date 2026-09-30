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
w(' * are LWJGL\'s), and the event is the one slopcraft.forge.Guis is handing a mod\'s screen (sc_event). There is no')
w(' * queue of its own to read: next() is always false, as the engine delivers every key itself. */')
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
w('    private static boolean eventState, repeat = true;')
w('    private static long eventNanos;')
w('')
w('    /** slopcraft.forge.Guis: the key event a mod\'s screen is being handed */')
w('    public static void sc_event(char c, int key, boolean down) {')
w('        eventChar = c;')
w('        eventKey = key;')
w('        eventState = down;')
w('        eventNanos = System.nanoTime();')
w('    }')
w('')
w('    public static void create() throws org.lwjgl.LWJGLException {}')
w('    public static boolean isCreated() { return true; }')
w('    public static void destroy() {}')
w('    public static void poll() {}')
w('    public static boolean isKeyDown(int key) { return key > 0 && key < KEYBOARD_SIZE && slopcraft.forge.NativeBridge.keyDown(key); }')
w('    public static synchronized String getKeyName(int key) { return key >= 0 && key < KEYBOARD_SIZE ? NAMES[key] : null; }')
w('    public static synchronized int getKeyIndex(String name) { Integer k = INDEX.get(name); return k == null ? KEY_NONE : k; }')
w('    public static int getNumKeyboardEvents() { return 0; }')
w('    public static boolean next() { return false; }')
w('    public static void enableRepeatEvents(boolean enable) { repeat = enable; }')
w('    public static boolean areRepeatEventsEnabled() { return repeat; }')
w('    public static int getKeyCount() { return %d; }' % len(keys))
w('    public static char getEventCharacter() { return eventChar; }')
w('    public static int getEventKey() { return eventKey; }')
w('    public static boolean getEventKeyState() { return eventState; }')
w('    public static long getEventNanoseconds() { return eventNanos; }')
w('    public static boolean isRepeatEvent() { return false; }')
w('}')

with open(DST, 'w', encoding='utf-8', newline='\n') as f:
    f.write('\n'.join(out) + '\n')
print('%s: %d keys' % (DST, len(keys)))

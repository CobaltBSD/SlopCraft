#!/usr/bin/env python3
"""gen_gl11.py - writes java/full/org/lwjgl/opengl/GL11.java, the Forge layer's stand-in for LWJGL 2's GL11.

A mod's renderer may call GL11 directly (glPushMatrix, glTranslatef, glEnable, glBegin/glVertex/glEnd ...). In the
layer there is no OpenGL context in the JVM - the engine draws - so the real class throws on every call. The
stand-in has every member the real one has (the constants with their values, every method with its signature, so
anything compiled against LWJGL links), and forwards what a renderer uses to GlStateManager / Tessellator, which
record the drawing for the engine to replay; everything else does nothing and returns zero.

The same for GL12, GL13 and GL14 (a third argument names the class): the layer reports GL 1.4 at most
(org.lwjgl.opengl.ContextCapabilities, java/tools/gen_glcaps.py), so what a mod may call of core GL is these.

Usage (from the project root; the output is checked in, so this only runs when the mapping changes):
    javap -constants -cp libraries/org/lwjgl/lwjgl/lwjgl/2.9.4-nightly-20150209/lwjgl-2.9.4-nightly-20150209.jar \\
        org.lwjgl.opengl.GL11 > build/tmp/gl11.txt
    python3 java/tools/gen_gl11.py build/tmp/gl11.txt java/full/org/lwjgl/opengl/GL11.java
    python3 java/tools/gen_gl11.py build/tmp/gl13.txt java/full/org/lwjgl/opengl/GL13.java GL13   (and GL12, GL14)
"""
import re
import sys

SRC, DST = sys.argv[1], sys.argv[2]
CLS = sys.argv[3] if len(sys.argv) > 3 else 'GL11'      # GL12, GL13, GL14: the same, for the core GL a mod may call
DRAW = 'slopcraft.forge.client.Draw'

GSM = 'net.minecraft.client.renderer.GlStateManager'

# glEnable / glDisable capabilities GlStateManager has a call for
CAPS = {
    3042: ('enableBlend', 'disableBlend'), 3008: ('enableAlpha', 'disableAlpha'),
    2896: ('enableLighting', 'disableLighting'), 2929: ('enableDepth', 'disableDepth'),
    2884: ('enableCull', 'disableCull'), 3553: ('enableTexture2D', 'disableTexture2D'),
    32826: ('enableRescaleNormal', 'disableRescaleNormal'), 2912: ('enableFog', 'disableFog'),
    32823: ('enablePolygonOffset', 'disablePolygonOffset'), 2903: ('enableColorMaterial', 'disableColorMaterial'),
}


def body(name, params, ret):
    """the statement(s) for a method, or None for the default (do nothing, return zero)"""
    a = ['p%d' % i for i in range(len(params))]
    f = lambda i: '(float) p%d' % i
    if name == 'glPushMatrix': return GSM + '.pushMatrix();'
    if name == 'glPopMatrix': return GSM + '.popMatrix();'
    if name in ('glTranslatef', 'glTranslated'): return '%s.translate(%s, %s, %s);' % (GSM, f(0), f(1), f(2))
    if name in ('glScalef', 'glScaled'): return '%s.scale(%s, %s, %s);' % (GSM, f(0), f(1), f(2))
    if name in ('glRotatef', 'glRotated'): return '%s.rotate(%s, %s, %s, %s);' % (GSM, f(0), f(1), f(2), f(3))
    if name.startswith('glColor') and name[7:8] in ('3', '4') and params and params[0] != 'java.nio.ByteBuffer' \
            and 'Buffer' not in params[0] and name != 'glColorMask' and name != 'glColorMaterial':
        t = params[0]
        if t == 'byte':
            conv = lambda i: '(p%d & 255) / 255.0F' % i
        else:
            conv = lambda i: '(float) p%d' % i
        alpha = conv(3) if len(params) >= 4 else '1.0F'
        return 'color(%s, %s, %s, %s);' % (conv(0), conv(1), conv(2), alpha)
    if name == 'glEnable' or name == 'glDisable':
        i = 0 if name == 'glEnable' else 1
        cases = ' '.join('case %d: %s.%s(); break;' % (k, GSM, v[i]) for k, v in sorted(CAPS.items()))
        return 'switch (p0) { %s default: break; }' % cases
    if name == 'glBlendFunc': return GSM + '.blendFunc(p0, p1);'
    if name == 'glAlphaFunc': return GSM + '.alphaFunc(p0, p1);'
    if name == 'glDepthMask': return GSM + '.depthMask(p0);'
    if name == 'glDepthFunc': return GSM + '.depthFunc(p0);'
    if name == 'glShadeModel': return GSM + '.shadeModel(p0);'
    if name == 'glLineWidth': return GSM + '.glLineWidth(p0);'
    if name == 'glPolygonOffset': return GSM + '.doPolygonOffset(p0, p1);'
    if name == 'glBindTexture': return GSM + '.bindTexture(p1);'
    if name == 'glMultMatrix' and params == ['java.nio.FloatBuffer']: return GSM + '.multMatrix(p0);'
    if name == 'glBegin': return 'begin(p0);'
    if name == 'glEnd': return 'end();'
    if re.match(r'glTexCoord2[fdis]$', name) and 'Buffer' not in params[0]:
        return 'u = (float) p0; v = (float) p1;'
    if re.match(r'glVertex[23][fdis]$', name) and 'Buffer' not in params[0]:
        return 'vertex(%s, %s, %s);' % (f(0), f(1), f(2) if len(params) == 3 else '0.0F')
    if name == 'glGenTextures' and not params: return 'return ++textures;'
    if name == 'glGenLists': return 'return slopcraft.forge.client.Draw.genLists(p0);'
    if name == 'glNewList': return 'slopcraft.forge.client.Draw.newList(p0, p1);'
    if name == 'glEndList': return 'slopcraft.forge.client.Draw.endList();'
    if name == 'glCallList': return 'slopcraft.forge.client.Draw.callList(p0);'
    if name == 'glDeleteLists': return 'slopcraft.forge.client.Draw.deleteLists(p0, p1);'
    if name == 'glGetString': return 'return %s.glString(p0);' % DRAW
    # the state the replay sets for a mod (mods_draw.c): texture environment (a glowing outline's constant colour),
    # fog parameters, attribute stack, cull face, matrix read back and loaded, clears
    if name == 'glTexEnvi': return '%s.texEnv(p0, p1, p2);' % DRAW
    if name == 'glTexEnvf': return '%s.texEnv(p0, p1, (int) p2);' % DRAW
    if name == 'glTexEnv' and params[2] == 'java.nio.FloatBuffer': return '%s.texEnvColor(p0, p1, p2);' % DRAW
    if name == 'glFogi': return '%s.fogi(p0, p1);' % DRAW
    if name == 'glFogf': return '%s.fogf(p0, p1);' % DRAW
    if name == 'glFog' and params[1] == 'java.nio.FloatBuffer': return '%s.fogv(p0, p1);' % DRAW
    if name == 'glPushAttrib': return '%s.pushAttrib(p0);' % DRAW
    if name == 'glPopAttrib': return '%s.popAttrib();' % DRAW
    if name == 'glCullFace': return '%s.cullFace(p0);' % DRAW
    if name == 'glClear': return '%s.clear(p0);' % DRAW
    if name == 'glGetFloat' and params == ['int', 'java.nio.FloatBuffer']: return '%s.getFloat(p0, p1);' % DRAW
    if name == 'glGetFloat' and params == ['int']:
        return 'return %s.getFloat1(p0);' % DRAW
    if name == 'glLoadMatrix' and params == ['java.nio.FloatBuffer']: return '%s.loadMatrix(p0);' % DRAW
    if name == 'glMatrixMode': return GSM + '.matrixMode(p0);'
    if name == 'glLoadIdentity': return GSM + '.loadIdentity();'
    if name == 'glOrtho': return '%s.ortho(p0, p1, p2, p3, p4, p5);' % DRAW
    if name == 'glFrustum': return '%s.frustum(p0, p1, p2, p3, p4, p5);' % DRAW
    # GL 1.2 - 1.4 (GL12, GL13, GL14): multitexturing is the engine's (the replay draws with unit 0; a mod's switch
    # to the light map's unit, and what it does there, is the engine's light and is not drawn), and blending
    if name == 'glActiveTexture': return '%s.activeTexture(p0);' % DRAW
    if name == 'glMultiTexCoord2f': return 'net.minecraft.client.renderer.OpenGlHelper.setLightmapTextureCoords(p0, p1, p2);'
    if name == 'glBlendFuncSeparate': return GSM + '.tryBlendFuncSeparate(p0, p1, p2, p3);'
    if name == 'glBlendColor': return '%s.blendColor(p0, p1, p2, p3);' % DRAW
    if name == 'glBlendEquation': return '%s.blendEquation(p0);' % DRAW
    return None


def default_return(ret):
    if ret == 'void': return ''
    if ret == 'boolean': return 'return false;'
    if ret in ('int', 'long', 'short', 'byte', 'char'): return 'return 0;'
    if ret in ('float', 'double'): return 'return 0;'
    return 'return null;'


consts, methods = [], []
for line in open(SRC):
    line = line.strip()
    m = re.match(r'public static final (\w+) (\w+) = (.*);$', line)
    if m:
        consts.append((m.group(1), m.group(2), m.group(3)))
        continue
    m = re.match(r'public static ([\w.\[\]<>]+) (\w+)\((.*)\);$', line)
    if m:
        params = [p.strip() for p in m.group(3).split(',')] if m.group(3).strip() else []
        methods.append((m.group(1), m.group(2), params))

out = []
out.append('/* org.lwjgl.opengl.%s, the Forge layer\'s stand-in - GENERATED by java/tools/gen_gl11.py from LWJGL 2.9.4\'s' % CLS)
out.append(' * %s; edit the generator, not this file.' % CLS)
out.append(' *')
out.append(' * There is no OpenGL context in the JVM (the engine draws), so the real class throws on every call. This one has')
out.append(' * every member the real one has, forwards what a mod\'s renderer uses to GlStateManager and Tessellator - which')
out.append(' * record the drawing for the engine to replay (slopcraft.forge.client.Draw, slopcraft.forge.GuiOps) - and does')
out.append(' * nothing for the rest. Immediate mode (glBegin, glTexCoord2, glVertex, glEnd) becomes one Tessellator draw. */')
out.append('package org.lwjgl.opengl;')
out.append('')
out.append('public final class %s {' % CLS)
out.append('    private %s() {}' % CLS)
out.append('')
for t, n, v in consts:
    out.append('    public static final %s %s = %s;' % (t, n, v))
out.append('')
out.append('    /* ---- immediate mode, as one Tessellator draw */')
out.append('    private static float u, v;')
out.append('    private static int textures = 1000000;')
out.append('    private static boolean drawing;')
out.append('')
out.append('    private static void begin(int mode) {')
out.append('        if (drawing) end();')
out.append('        net.minecraft.client.renderer.Tessellator.getInstance().getBuffer().begin(mode, net.minecraft.client.renderer.vertex.DefaultVertexFormats.POSITION_TEX);')
out.append('        drawing = true;')
out.append('    }')
out.append('')
out.append('    private static void vertex(float x, float y, float z) {')
out.append('        if (drawing) net.minecraft.client.renderer.Tessellator.getInstance().getBuffer().pos(x, y, z).tex(u, v).endVertex();')
out.append('    }')
out.append('')
out.append('    private static void end() {')
out.append('        if (!drawing) return;')
out.append('        drawing = false;')
out.append('        net.minecraft.client.renderer.Tessellator.getInstance().draw();')
out.append('    }')
out.append('')
out.append('    private static void color(float r, float g, float b, float a) { if (!drawing) %s.color(r, g, b, a); }' % GSM)
out.append('')
seen = set()
for ret, name, params in methods:
    sig = (name, tuple(params))
    if sig in seen:
        continue
    seen.add(sig)
    decl = ', '.join('%s p%d' % (t, i) for i, t in enumerate(params))
    b = body(name, params, ret)
    if b is None:
        b = default_return(ret)
    elif ret != 'void' and not b.startswith('return'):
        b = b + ' ' + default_return(ret)
    out.append('    public static %s %s(%s) { %s }' % (ret, name, decl, b))
out.append('}')
open(DST, 'w', newline='\n').write('\n'.join(out) + '\n')
print('%d constants, %d methods' % (len(consts), len(seen)))

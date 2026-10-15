#!/usr/bin/env python3
"""gen_gl11.py - writes java/full/slopcraft/forge/client/GL11Recorder.java (and GL12Recorder ... GL14Recorder): the
calls of LWJGL 2's core GL classes that the Forge layer does not hand to OpenGL as they are.

Every GL class is LWJGL's own bytecode here, on the engine's GL context (slopcraft.forge.client.GLBridge;
java/tools/ShimGen.java, emitLwjglStandIns), except for the methods of the same name and signature as one in the
recorder for the class, which call it instead:

  - what is recorded with the drawing a mod does through vanilla's calls - the matrix stack, the colour, the
    capabilities and blending GlStateManager has calls for, the texture environment, fog, the attribute stack,
    clears, display lists - and replayed by the engine (slopcraft.forge.client.Draw, slopcraft.forge.GuiOps): a
    matrix pushed one way and popped the other must be one stack;
  - immediate mode (glBegin, glTexCoord2, glColor, glNormal3, glVertex, glEnd), as one Tessellator draw whose vertices
    carry the texture coordinate, colour and normal current as each was made (the colour and normal GlStateManager
    has when glBegin comes, as GL has them);
  - texture objects, which are the engine's (a mod's texture id names an engine texture of its own pixels:
    slopcraft.forge.client.GLTextures, TextureUtil): made, bound, filled and deleted there. Their parameters, copies
    and reads are GL's own calls on the GL texture the id stands for (GLBridge.sync binds it), and an image the
    engine's copy does not hold is the driver's (GLTextures.image);
  - the texture unit a mod makes active and the light map coordinates it sets there (glActiveTexture,
    glMultiTexCoord2f), which the replay carries.

Usage (from the project root; the output is checked in, so this only runs when the mapping changes):
    javap -constants -cp libraries/org/lwjgl/lwjgl/lwjgl/2.9.4-nightly-20150209/lwjgl-2.9.4-nightly-20150209.jar \\
        org.lwjgl.opengl.GL11 > build/tmp/gl11.txt
    python3 java/tools/gen_gl11.py build/tmp/gl11.txt java/full/slopcraft/forge/client/GL11Recorder.java
    python3 java/tools/gen_gl11.py build/tmp/gl13.txt java/full/slopcraft/forge/client/GL13Recorder.java GL13   (and GL12, GL14)
"""
import re
import sys

SRC, DST = sys.argv[1], sys.argv[2]
CLS = sys.argv[3] if len(sys.argv) > 3 else 'GL11'
DRAW = 'slopcraft.forge.client.Draw'
TEX = 'slopcraft.forge.client.GLTextures'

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
    """the statement(s) for a method, or None for LWJGL's own (the GL call itself)"""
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
        # any other capability (the scissor or the stencil test) is GL's own, in its place among the recorded calls
        return 'switch (p0) { %s default: slopcraft.forge.client.GLBridge.capability(p0, %s); break; }' % (cases, 'true' if i == 0 else 'false')
    if name == 'glBlendFunc': return GSM + '.blendFunc(p0, p1);'
    if name == 'glAlphaFunc': return GSM + '.alphaFunc(p0, p1);'
    if name == 'glDepthMask': return GSM + '.depthMask(p0);'
    if name == 'glDepthFunc': return GSM + '.depthFunc(p0);'
    if name == 'glShadeModel': return GSM + '.shadeModel(p0);'
    if name == 'glLineWidth': return GSM + '.glLineWidth(p0);'
    if name == 'glPolygonOffset': return GSM + '.doPolygonOffset(p0, p1);'
    if name == 'glBindTexture': return '%s.bind(p1);' % TEX
    if name == 'glMultMatrix' and params == ['java.nio.FloatBuffer']: return GSM + '.multMatrix(p0);'
    if name == 'glBegin': return 'begin(p0);'
    if re.match(r'glNormal3[fdbi]$', name):
        conv = (lambda i: '(p%d / 127.0F)' % i) if params[0] == 'byte' else (lambda i: '(p%d / 2147483647.0F)' % i) if params[0] == 'int' else (lambda i: '(float) p%d' % i)
        return 'normal(%s, %s, %s);' % (conv(0), conv(1), conv(2))
    if name == 'glEnd': return 'end();'
    if re.match(r'glTexCoord2[fdis]$', name) and 'Buffer' not in params[0]:
        return 'u = (float) p0; v = (float) p1;'
    if re.match(r'glVertex[23][fdis]$', name) and 'Buffer' not in params[0]:
        return 'vertex(%s, %s, %s);' % (f(0), f(1), f(2) if len(params) == 3 else '0.0F')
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
    if name == 'glOrtho': return '%s.ortho(p0, p1, p2, p3, p4, p5);' % GSM
    if name == 'glFrustum': return '%s.frustum(p0, p1, p2, p3, p4, p5);' % DRAW
    # GL 1.2 - 1.4 (GL12, GL13, GL14): the texture unit (what a mod binds and sets is on the unit it made active:
    # the light map's, a hurt mob's flash), the light map coordinates, and blending
    if name == 'glActiveTexture': return '%s.activeTexture(p0);' % DRAW
    if name == 'glMultiTexCoord2f': return '%s.multiTexCoord(p0, p1, p2);' % DRAW
    if name == 'glBlendFuncSeparate': return GSM + '.tryBlendFuncSeparate(p0, p1, p2, p3);'
    if name == 'glBlendColor': return '%s.blendColor(p0, p1, p2, p3);' % DRAW
    if name == 'glBlendEquation': return '%s.blendEquation(p0);' % DRAW
    # texture objects: the engine's
    if name == 'glGenTextures' and not params: return 'return %s.gen();' % TEX
    if name == 'glGenTextures' and params == ['java.nio.IntBuffer']: return '%s.gen(p0);' % TEX
    if name == 'glDeleteTextures' and params == ['int']: return '%s.delete(p0);' % TEX
    if name == 'glDeleteTextures' and params == ['java.nio.IntBuffer']: return '%s.delete(p0);' % TEX
    if name == 'glTexImage2D' and len(params) == 9 and params[8].startswith('java.nio.'):
        return '%s.image(p0, p1, p2, p3, p4, p5, p6, p7, p8);' % TEX
    if name == 'glTexSubImage2D' and len(params) == 9 and params[8].startswith('java.nio.'):
        return '%s.subImage(p0, p1, p2, p3, p4, p5, p6, p7, p8);' % TEX
    return None


def default_return(ret):
    if ret == 'void': return ''
    if ret == 'boolean': return 'return false;'
    if ret in ('int', 'long', 'short', 'byte', 'char'): return 'return 0;'
    if ret in ('float', 'double'): return 'return 0;'
    return 'return null;'


methods = []
for line in open(SRC):
    line = line.strip()
    m = re.match(r'public static ([\w.\[\]<>]+) (\w+)\((.*)\);$', line)
    if m:
        params = [p.strip() for p in m.group(3).split(',')] if m.group(3).strip() else []
        methods.append((m.group(1), m.group(2), params))

out = []
out.append('/* %sRecorder - the %s calls the Forge layer does not hand to OpenGL as they are - GENERATED by java/tools/gen_gl11.py' % (CLS, CLS))
out.append(' * from LWJGL 2.9.4\'s %s; edit the generator, not this file.' % CLS)
out.append(' *')
out.append(' * Each method here stands in for the %s method of the same name and signature (java/tools/ShimGen.java,' % CLS)
out.append(' * emitLwjglStandIns): what is recorded with a mod\'s drawing (the matrix stack, the colour, the capabilities and')
out.append(' * blending GlStateManager has calls for, the texture environment, fog, clears, display lists) goes where')
out.append(' * GlStateManager\'s calls go - slopcraft.forge.client.Draw, slopcraft.forge.GuiOps - immediate mode (glBegin,')
out.append(' * glTexCoord2, glVertex, glEnd) becomes one Tessellator draw, and texture objects are the engine\'s')
out.append(' * (slopcraft.forge.client.GLTextures). Every other %s method is LWJGL\'s own, on the engine\'s context' % CLS)
out.append(' * (slopcraft.forge.client.GLBridge). */')
out.append('package slopcraft.forge.client;')
out.append('')
out.append('public final class %sRecorder {' % CLS)
out.append('    private %sRecorder() {}' % CLS)
out.append('')
out.append('    /* ---- immediate mode, as one Tessellator draw: each vertex with the coordinate, colour and normal current then */')
out.append('    private static float u, v, r = 1.0F, g = 1.0F, b = 1.0F, a = 1.0F, nx, ny, nz = 1.0F;')
out.append('    private static boolean colored;')
out.append('    private static boolean drawing;')
out.append('')
out.append('    private static void begin(int mode) {')
out.append('        if (drawing) end();')
out.append('        float[] c = %s.sc_currentColor(), n = %s.sc_currentNormal();' % (GSM, GSM))
out.append('        r = c[0]; g = c[1]; b = c[2]; a = c[3]; nx = n[0]; ny = n[1]; nz = n[2];')
out.append('        colored = false;')
out.append('        net.minecraft.client.renderer.Tessellator.getInstance().getBuffer().begin(mode, net.minecraft.client.renderer.vertex.DefaultVertexFormats.POSITION_TEX_COLOR_NORMAL);')
out.append('        drawing = true;')
out.append('    }')
out.append('')
out.append('    private static void vertex(float x, float y, float z) {')
out.append('        if (drawing) net.minecraft.client.renderer.Tessellator.getInstance().getBuffer().pos(x, y, z).tex(u, v).color(r, g, b, a).normal(nx, ny, nz).endVertex();')
out.append('    }')
out.append('')
out.append('    private static void end() {')
out.append('        if (!drawing) return;')
out.append('        drawing = false;')
out.append('        net.minecraft.client.renderer.Tessellator.getInstance().draw();')
out.append('        if (colored) %s.color(r, g, b, a);    // the last glColor is the current colour after glEnd' % GSM)
out.append('    }')
out.append('')
out.append('    private static void color(float cr, float cg, float cb, float ca) {')
out.append('        if (drawing) { r = cr; g = cg; b = cb; a = ca; colored = true; }')
out.append('        else %s.color(cr, cg, cb, ca);' % GSM)
out.append('    }')
out.append('')
out.append('    private static void normal(float x, float y, float z) {')
out.append('        if (drawing) { nx = x; ny = y; nz = z; }')
out.append('        else %s.glNormal3f(x, y, z);' % GSM)
out.append('    }')
out.append('')
seen = set()
n = 0
for ret, name, params in methods:
    sig = (name, tuple(params))
    if sig in seen:
        continue
    seen.add(sig)
    b = body(name, params, ret)
    if b is None:
        continue
    if ret != 'void' and not b.startswith('return'):
        b = (b + ' ' + default_return(ret)).strip()
    decl = ', '.join('%s p%d' % (t, i) for i, t in enumerate(params))
    out.append('    public static %s %s(%s) { %s }' % (ret, name, decl, b))
    n += 1
out.append('}')
open(DST, 'w', newline='\n').write('\n'.join(out) + '\n')
print('%s: %d methods recorded' % (CLS, n))

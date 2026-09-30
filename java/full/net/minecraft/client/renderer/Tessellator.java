/* net.minecraft.client.renderer.Tessellator, bridged: one BufferBuilder, whose batch draw() hands to the drawing pass
 * being recorded (BufferBuilder.sc_emit). */
package net.minecraft.client.renderer;

public class Tessellator {
    private static final Tessellator INSTANCE = new Tessellator(2097152);
    private final BufferBuilder buffer;

    public static Tessellator getInstance() { return INSTANCE; }

    public Tessellator(int bufferSize) { this.buffer = new BufferBuilder(bufferSize); }

    public void draw() {
        buffer.finishDrawing();
        buffer.sc_emit();
        buffer.reset();
    }

    public BufferBuilder getBuffer() { return buffer; }
}

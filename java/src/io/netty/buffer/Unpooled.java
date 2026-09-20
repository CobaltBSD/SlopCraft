/* netty 4.1 Unpooled API subset, written from scratch for SlopCraft. */
package io.netty.buffer;

public final class Unpooled {
    private Unpooled() {}
    public static final ByteBuf EMPTY_BUFFER = new SCHeapByteBuf(new byte[0], 0);
    public static ByteBuf buffer() { return new SCHeapByteBuf(new byte[256], 0); }
    public static ByteBuf buffer(int n) { return new SCHeapByteBuf(new byte[Math.max(1, n)], 0); }
    public static ByteBuf directBuffer() { return buffer(); }
    public static ByteBuf wrappedBuffer(byte[] a) { return new SCHeapByteBuf(a, a.length); }
    public static ByteBuf copiedBuffer(byte[] a) { return new SCHeapByteBuf(a.clone(), a.length); }
    public static ByteBuf copiedBuffer(ByteBuf b) { return b.copy(); }
}

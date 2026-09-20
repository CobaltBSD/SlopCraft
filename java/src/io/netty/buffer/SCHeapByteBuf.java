/* netty-compatible heap ByteBuf, written from scratch for SlopCraft (not a netty class name). */
package io.netty.buffer;

import java.nio.charset.Charset;

class SCHeapByteBuf extends ByteBuf {
    byte[] a;
    int r, w, mr, mw;
    SCHeapByteBuf(byte[] a, int w) { this.a = a; this.w = w; }
    public int capacity() { return a.length; }
    public ByteBuf capacity(int n) { a = java.util.Arrays.copyOf(a, n); if (w > n) w = n; if (r > w) r = w; return this; }
    public int readerIndex() { return r; }
    public ByteBuf readerIndex(int i) { if (i < 0 || i > w) throw new IndexOutOfBoundsException(); r = i; return this; }
    public int writerIndex() { return w; }
    public ByteBuf writerIndex(int i) { if (i < r || i > a.length) throw new IndexOutOfBoundsException(); w = i; return this; }
    public int readableBytes() { return w - r; }
    public int writableBytes() { return Integer.MAX_VALUE - w; }
    public boolean isReadable() { return w > r; }
    public boolean isReadable(int n) { return w - r >= n; }
    public ByteBuf clear() { r = w = 0; return this; }
    public ByteBuf markReaderIndex() { mr = r; return this; }
    public ByteBuf resetReaderIndex() { r = mr; return this; }
    public ByteBuf markWriterIndex() { mw = w; return this; }
    public ByteBuf resetWriterIndex() { w = mw; return this; }
    public ByteBuf ensureWritable(int n) { if (w + n > a.length) a = java.util.Arrays.copyOf(a, Math.max(a.length * 2, w + n)); return this; }
    public ByteBuf skipBytes(int n) { need(n); r += n; return this; }
    private void need(int n) { if (w - r < n) throw new IndexOutOfBoundsException("readerIndex(" + r + ") + length(" + n + ") exceeds writerIndex(" + w + ")"); }
    public byte getByte(int i) { return a[i]; }
    public short getUnsignedByte(int i) { return (short) (a[i] & 0xFF); }
    public short getShort(int i) { return (short) ((a[i] << 8) | (a[i + 1] & 0xFF)); }
    public int getInt(int i) { return (a[i] << 24) | ((a[i + 1] & 0xFF) << 16) | ((a[i + 2] & 0xFF) << 8) | (a[i + 3] & 0xFF); }
    public long getLong(int i) { return ((long) getInt(i) << 32) | (getInt(i + 4) & 0xFFFFFFFFL); }
    public ByteBuf setByte(int i, int v) { a[i] = (byte) v; return this; }
    public ByteBuf setInt(int i, int v) { a[i] = (byte) (v >> 24); a[i + 1] = (byte) (v >> 16); a[i + 2] = (byte) (v >> 8); a[i + 3] = (byte) v; return this; }
    public boolean readBoolean() { return readByte() != 0; }
    public byte readByte() { need(1); return a[r++]; }
    public short readUnsignedByte() { return (short) (readByte() & 0xFF); }
    public short readShort() { need(2); short v = getShort(r); r += 2; return v; }
    public int readUnsignedShort() { return readShort() & 0xFFFF; }
    public int readMedium() { need(3); int v = (a[r] << 16) | ((a[r + 1] & 0xFF) << 8) | (a[r + 2] & 0xFF); r += 3; return v; }
    public int readInt() { need(4); int v = getInt(r); r += 4; return v; }
    public long readUnsignedInt() { return readInt() & 0xFFFFFFFFL; }
    public long readLong() { need(8); long v = getLong(r); r += 8; return v; }
    public char readChar() { return (char) readShort(); }
    public float readFloat() { return Float.intBitsToFloat(readInt()); }
    public double readDouble() { return Double.longBitsToDouble(readLong()); }
    public ByteBuf readBytes(byte[] dst) { return readBytes(dst, 0, dst.length); }
    public ByteBuf readBytes(byte[] dst, int off, int len) { need(len); System.arraycopy(a, r, dst, off, len); r += len; return this; }
    public ByteBuf readBytes(int len) { byte[] b = new byte[len]; readBytes(b); return new SCHeapByteBuf(b, len); }
    public ByteBuf readBytes(ByteBuf dst) { return readBytes(dst, Math.min(readableBytes(), dst.writableBytes())); }
    public ByteBuf readBytes(ByteBuf dst, int len) { byte[] b = new byte[len]; readBytes(b); dst.writeBytes(b); return this; }
    public ByteBuf readSlice(int len) { return readBytes(len); }
    public CharSequence readCharSequence(int len, Charset cs) { byte[] b = new byte[len]; readBytes(b); return new String(b, cs); }
    public ByteBuf writeBoolean(boolean v) { return writeByte(v ? 1 : 0); }
    public ByteBuf writeByte(int v) { ensureWritable(1); a[w++] = (byte) v; return this; }
    public ByteBuf writeShort(int v) { ensureWritable(2); a[w++] = (byte) (v >> 8); a[w++] = (byte) v; return this; }
    public ByteBuf writeMedium(int v) { ensureWritable(3); a[w++] = (byte) (v >> 16); a[w++] = (byte) (v >> 8); a[w++] = (byte) v; return this; }
    public ByteBuf writeInt(int v) { ensureWritable(4); setInt(w, v); w += 4; return this; }
    public ByteBuf writeLong(long v) { writeInt((int) (v >> 32)); return writeInt((int) v); }
    public ByteBuf writeChar(int v) { return writeShort(v); }
    public ByteBuf writeFloat(float v) { return writeInt(Float.floatToIntBits(v)); }
    public ByteBuf writeDouble(double v) { return writeLong(Double.doubleToLongBits(v)); }
    public ByteBuf writeBytes(byte[] src) { return writeBytes(src, 0, src.length); }
    public ByteBuf writeBytes(byte[] src, int off, int len) { ensureWritable(len); System.arraycopy(src, off, a, w, len); w += len; return this; }
    public ByteBuf writeBytes(ByteBuf src) { return writeBytes(src, src.readableBytes()); }
    public ByteBuf writeBytes(ByteBuf src, int len) { byte[] b = new byte[len]; src.readBytes(b); return writeBytes(b); }
    public ByteBuf writeZero(int len) { ensureWritable(len); w += len; return this; }
    public int writeCharSequence(CharSequence s, Charset cs) { byte[] b = s.toString().getBytes(cs); writeBytes(b); return b.length; }
    public boolean hasArray() { return true; }
    public byte[] array() { return a; }
    public int arrayOffset() { return 0; }
    public ByteBuf copy() { return new SCHeapByteBuf(java.util.Arrays.copyOfRange(a, r, w), w - r); }
    public ByteBuf slice() { return copy(); }
    public ByteBuf duplicate() { SCHeapByteBuf b = new SCHeapByteBuf(a, w); b.r = r; return b; }
    public String toString(Charset cs) { return new String(a, r, w - r, cs); }
    public boolean release() { return true; }
    public ByteBuf retain() { return this; }
    public int refCnt() { return 1; }
    public String toString() { return "SCHeapByteBuf(ridx: " + r + ", widx: " + w + ")"; }
}

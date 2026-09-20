/* Forge 1.12.2 API, written from scratch for SlopCraft. */
package net.minecraftforge.fml.common;

public class LoaderException extends RuntimeException {
    public LoaderException() {}
    public LoaderException(String msg) { super(msg); }
    public LoaderException(Throwable t) { super(t); }
    public LoaderException(String msg, Throwable t) { super(msg, t); }
}

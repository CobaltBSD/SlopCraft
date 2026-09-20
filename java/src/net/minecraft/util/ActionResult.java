/* Minecraft 1.12.2 API, written from scratch for SlopCraft. */
package net.minecraft.util;

public class ActionResult<T> {
    private final EnumActionResult type;
    private final T result;
    public ActionResult(EnumActionResult type, T result) { this.type = type; this.result = result; }
    public EnumActionResult getType() { return type; }
    public T getResult() { return result; }
    public static <T> ActionResult<T> newResult(EnumActionResult type, T result) { return new ActionResult<>(type, result); }
}

/* Forge 1.12.2 API, written from scratch for SlopCraft. */
package net.minecraftforge.fml.common.eventhandler;

import java.lang.reflect.Type;

public class GenericEvent<T> extends Event implements IGenericEvent<T> {
    private Class<T> type;
    public GenericEvent() {}
    protected GenericEvent(Class<T> type) { this.type = type; }
    public Type getGenericType() { return type; }
}

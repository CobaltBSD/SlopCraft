/* Forge 1.12.2 API, written from scratch for SlopCraft. */
package net.minecraftforge.fml.common.eventhandler;

public interface IEventExceptionHandler {
    void handleException(EventBus bus, Event event, IEventListener[] listeners, int index, Throwable throwable);
}

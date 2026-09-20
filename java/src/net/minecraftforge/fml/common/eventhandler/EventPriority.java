/* Forge 1.12.2 API, written from scratch for SlopCraft. */
package net.minecraftforge.fml.common.eventhandler;

public enum EventPriority implements IEventListener {
    HIGHEST, HIGH, NORMAL, LOW, LOWEST;
    public void invoke(Event event) { event.setPhase(this); }
}

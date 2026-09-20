/* Forge 1.12.2 API subset, written from scratch for SlopCraft (in-process delivery). */
package net.minecraftforge.fml.common.network;

public final class FMLEventChannel {
    private final String name;
    private final java.util.List<Object> handlers = new java.util.ArrayList<>();
    FMLEventChannel(String name) { this.name = name; }
    public void register(Object o) { handlers.add(o); }
    public void unregister(Object o) { handlers.remove(o); }
    public String sc_name() { return name; }
}

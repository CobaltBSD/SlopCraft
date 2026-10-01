/* Forge 1.12.2 API, written from scratch for SlopCraft: messages are queued per receiving mod and delivered as an
 * IMCEvent between init and postInit. */
package net.minecraftforge.fml.common.event;

import java.util.*;
import net.minecraft.item.ItemStack;
import net.minecraft.nbt.NBTTagCompound;
import net.minecraft.util.ResourceLocation;
import net.minecraftforge.fml.common.Loader;
import net.minecraftforge.fml.common.LoaderState;
import net.minecraftforge.fml.common.ModContainer;

public class FMLInterModComms {
    static final Map<String, List<IMCMessage>> QUEUE = new HashMap<>();

    public static class IMCEvent extends FMLEvent {
        public IMCEvent() {}
        public com.google.common.collect.ImmutableList<IMCMessage> getMessages() { List<IMCMessage> l = QUEUE.remove(sc_container().getModId()); return com.google.common.collect.ImmutableList.copyOf(l == null ? Collections.<IMCMessage>emptyList() : l); }
    }

    public static final class IMCMessage {
        public final String key;
        private final Object value;
        private String sender;
        private final boolean function;
        IMCMessage(String key, Object value) { this(key, value, false); }
        IMCMessage(String key, Object value, boolean function) { this.key = key; this.value = value; this.function = function; }
        public String getSender() { return sender; }
        public String getStringValue() { return (String) value; }
        public NBTTagCompound getNBTValue() { return (NBTTagCompound) value; }
        public ItemStack getItemStackValue() { return (ItemStack) value; }
        public ResourceLocation getResourceLocationValue() { return (ResourceLocation) value; }
        public Class<?> getMessageType() { return function ? java.util.function.Function.class : value.getClass(); }
        public boolean isStringMessage() { return value instanceof String; }
        public boolean isItemStackMessage() { return value instanceof ItemStack; }
        public boolean isNBTMessage() { return value instanceof NBTTagCompound; }
        public boolean isResourceLocationMessage() { return value instanceof ResourceLocation; }
        public boolean isFunctionMessage() { return function; }
        /** Forge's: the function the message names, made from its class (with a public no-argument constructor) */
        @SuppressWarnings("unchecked")
        public <T, V> java.util.Optional<java.util.function.Function<T, V>> getFunctionValue(Class<T> functionFrom, Class<V> functionTo) {
            if (!function) throw new ClassCastException("The message " + key + " is not a function");
            try {
                Class<?> c = Class.forName((String) value, true, Loader.instance().getModClassLoader());
                return java.util.Optional.of((java.util.function.Function<T, V>) c.getDeclaredConstructor().newInstance());
            } catch (Exception e) {
                slopcraft.forge.Host.log(1, "forge: the IMC function " + value + " from " + sender + " could not be made: " + e);
                return java.util.Optional.empty();
            }
        }
    }

    private static boolean enqueue(String modId, String key, Object value) { return enqueue(modId, key, value, false, null); }

    private static boolean enqueue(String modId, String key, Object value, boolean function, ModContainer from) {
        IMCMessage m = new IMCMessage(key, value, function);
        ModContainer active = from != null ? from : Loader.instance().activeModContainer();
        m.sender = active == null ? "minecraft" : active.getModId();
        QUEUE.computeIfAbsent(modId, k -> new ArrayList<>()).add(m);
        return Loader.isModLoaded(modId) && !Loader.instance().hasReachedState(LoaderState.POSTINITIALIZATION);
    }

    /** the container of a mod's @Mod object */
    private static ModContainer containerOf(Object mod) {
        for (ModContainer c : Loader.instance().getModList()) if (c.getMod() == mod) return c;
        return null;
    }
    public static boolean sendMessage(String modId, String key, NBTTagCompound value) { return enqueue(modId, key, value); }
    public static boolean sendMessage(String modId, String key, ItemStack value) { return enqueue(modId, key, value); }
    public static boolean sendMessage(String modId, String key, ResourceLocation value) { return enqueue(modId, key, value); }
    public static boolean sendMessage(String modId, String key, String value) { return enqueue(modId, key, value); }
    /* runtime messages: queued for the mod, which fetches them (fetchRuntimeMessages) whenever it likes */
    public static void sendRuntimeMessage(Object sourceMod, String modId, String key, String value) { enqueue(modId, key, value, false, containerOf(sourceMod)); }
    public static void sendRuntimeMessage(Object sourceMod, String modId, String key, NBTTagCompound value) { enqueue(modId, key, value, false, containerOf(sourceMod)); }
    public static void sendRuntimeMessage(Object sourceMod, String modId, String key, ItemStack value) { enqueue(modId, key, value, false, containerOf(sourceMod)); }
    public static void sendRuntimeMessage(Object sourceMod, String modId, String key, ResourceLocation value) { enqueue(modId, key, value, false, containerOf(sourceMod)); }
    public static <T, V> boolean sendFunctionMessage(String modId, String key, String functionClassName) { return enqueue(modId, key, functionClassName, true, null); }
    public static void sendRuntimeFunctionMessage(Object sourceMod, String modId, String key, String functionClassName) { enqueue(modId, key, functionClassName, true, containerOf(sourceMod)); }
    public static com.google.common.collect.ImmutableList<IMCMessage> fetchRuntimeMessages(Object forMod) {
        ModContainer mc = containerOf(forMod);
        if (mc == null) mc = Loader.instance().activeModContainer();
        List<IMCMessage> l = mc == null ? null : QUEUE.remove(mc.getModId());
        return com.google.common.collect.ImmutableList.copyOf(l == null ? Collections.<IMCMessage>emptyList() : l);
    }
}

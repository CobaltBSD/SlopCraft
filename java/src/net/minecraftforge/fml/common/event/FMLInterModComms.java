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
        IMCMessage(String key, Object value) { this.key = key; this.value = value; }
        public String getSender() { return sender; }
        public String getStringValue() { return (String) value; }
        public NBTTagCompound getNBTValue() { return (NBTTagCompound) value; }
        public ItemStack getItemStackValue() { return (ItemStack) value; }
        public ResourceLocation getResourceLocationValue() { return (ResourceLocation) value; }
        public Class<?> getMessageType() { return value.getClass(); }
        public boolean isStringMessage() { return value instanceof String; }
        public boolean isItemStackMessage() { return value instanceof ItemStack; }
        public boolean isNBTMessage() { return value instanceof NBTTagCompound; }
        public boolean isResourceLocationMessage() { return value instanceof ResourceLocation; }
        public boolean isFunctionMessage() { return false; }
    }

    private static boolean enqueue(String modId, String key, Object value) {
        IMCMessage m = new IMCMessage(key, value);
        ModContainer active = Loader.instance().activeModContainer();
        m.sender = active == null ? "minecraft" : active.getModId();
        QUEUE.computeIfAbsent(modId, k -> new ArrayList<>()).add(m);
        return Loader.isModLoaded(modId) && !Loader.instance().hasReachedState(LoaderState.POSTINITIALIZATION);
    }
    public static boolean sendMessage(String modId, String key, NBTTagCompound value) { return enqueue(modId, key, value); }
    public static boolean sendMessage(String modId, String key, ItemStack value) { return enqueue(modId, key, value); }
    public static boolean sendMessage(String modId, String key, ResourceLocation value) { return enqueue(modId, key, value); }
    public static boolean sendMessage(String modId, String key, String value) { return enqueue(modId, key, value); }
    public static void sendRuntimeMessage(Object sourceMod, String modId, String key, String value) { enqueue(modId, key, value); }
    public static <T, V> boolean sendFunctionMessage(String modId, String key, String functionClassName) { return enqueue(modId, key, functionClassName); }
    public static com.google.common.collect.ImmutableList<IMCMessage> fetchRuntimeMessages(Object forMod) {
        ModContainer mc = Loader.instance().activeModContainer();
        List<IMCMessage> l = mc == null ? null : QUEUE.remove(mc.getModId());
        return com.google.common.collect.ImmutableList.copyOf(l == null ? Collections.<IMCMessage>emptyList() : l);
    }
}

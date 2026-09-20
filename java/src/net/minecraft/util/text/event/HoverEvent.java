/* Minecraft 1.12.2 API, written from scratch for SlopCraft. */
package net.minecraft.util.text.event;

import net.minecraft.util.text.ITextComponent;

public class HoverEvent {
    public enum Action {
        SHOW_TEXT("show_text", true), SHOW_ACHIEVEMENT("show_achievement", true), SHOW_ITEM("show_item", true), SHOW_ENTITY("show_entity", true);
        private final String canonicalName; private final boolean allowedInChat;
        Action(String n, boolean a) { canonicalName = n; allowedInChat = a; }
        public boolean shouldAllowInChat() { return allowedInChat; }
        public String getCanonicalName() { return canonicalName; }
        public static Action getValueByCanonicalName(String n) { for (Action a : values()) if (a.canonicalName.equals(n)) return a; return null; }
    }
    private final Action action;
    private final ITextComponent value;
    public HoverEvent(Action a, ITextComponent v) { action = a; value = v; }
    public Action getAction() { return action; }
    public ITextComponent getValue() { return value; }
}

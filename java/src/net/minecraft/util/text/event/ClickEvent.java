/* Minecraft 1.12.2 API, written from scratch for SlopCraft. */
package net.minecraft.util.text.event;

public class ClickEvent {
    public enum Action {
        OPEN_URL("open_url", true), OPEN_FILE("open_file", false), RUN_COMMAND("run_command", true), SUGGEST_COMMAND("suggest_command", true), CHANGE_PAGE("change_page", true);
        private final String canonicalName; private final boolean allowedInChat;
        Action(String n, boolean a) { canonicalName = n; allowedInChat = a; }
        public boolean shouldAllowInChat() { return allowedInChat; }
        public String getCanonicalName() { return canonicalName; }
        public static Action getValueByCanonicalName(String n) { for (Action a : values()) if (a.canonicalName.equals(n)) return a; return null; }
    }
    private final Action action;
    private final String value;
    public ClickEvent(Action a, String v) { action = a; value = v; }
    public Action getAction() { return action; }
    public String getValue() { return value; }
}

/* Commands - the commands Forge mods register (FMLServerStartingEvent.registerServerCommand), by name and alias. */
package slopcraft.forge;

import net.minecraft.command.ICommand;

import java.util.LinkedHashMap;
import java.util.Map;

public final class Commands {
    private Commands() {}
    static final Map<String, ICommand> BY_NAME = new LinkedHashMap<>();

    /** a Forge mod's command (or alias) of this name: src/commands.c's function files may name it */
    static boolean has(String name) { return name != null && BY_NAME.containsKey(name); }

    public static void register(ICommand c) {
        if (c == null || c.getName() == null) return;
        BY_NAME.put(c.getName(), c);
        if (c.getAliases() != null) for (String a : c.getAliases()) BY_NAME.putIfAbsent(a, c);
        Host.log(0, "forge: command /" + c.getName() + " registered");
        // a Forge mod's command runs before the engine looks for its own (CommandEvent), so a Lua mod's command of
        // the same name - or alias - would silently never run again: say so
        java.util.List<String> names = new java.util.ArrayList<>();
        names.add(c.getName());
        if (c.getAliases() != null) names.addAll(c.getAliases());
        for (String n : names) {
            String owner;
            try { owner = Engine.commandOwner(n); } catch (Throwable t) { owner = null; }
            if (owner != null && !owner.equals("minecraft"))
                Host.log(1, "forge: /" + n + " of a Forge mod hides the Lua mod " + owner + "'s /" + n + ", which no longer runs");
        }
    }

    /** A command the engine runs itself - vanilla's, or a Lua mod's - as the ICommand a CommandEvent names: Forge's
     *  CommandHandler fires the event for every command, so a Forge mod's handler may veto those as well. */
    private static final class EngineCommand extends net.minecraft.command.CommandBase {
        private final String name;
        EngineCommand(String name) { this.name = name; }
        @Override public String getName() { return name; }
        @Override public String getUsage(net.minecraft.command.ICommandSender sender) { return "/" + name; }
        @Override public void execute(net.minecraft.server.MinecraftServer server, net.minecraft.command.ICommandSender sender, String[] args) {}
    }
    private static final Map<String, ICommand> ENGINE = new java.util.HashMap<>();

    /** the ICommand standing for a command the engine runs (vanilla's, a Lua mod's), one per name */
    public static synchronized ICommand engineCommand(String name) {
        return ENGINE.computeIfAbsent(name.toLowerCase(java.util.Locale.ROOT), EngineCommand::new);
    }
    /** a Forge mod's command of that name (or alias), or null */
    public static ICommand forgeCommand(String name) { return name == null ? null : BY_NAME.get(name); }
    /** the Forge mods' commands, by name and alias */
    public static Map<String, ICommand> forgeCommands() { return java.util.Collections.unmodifiableMap(BY_NAME); }

    /** The engine is about to run a command line (MOD_EV_COMMAND): Forge's CommandEvent for it, and - for a Forge
     *  mod's command - the command itself, run here (ICommand.execute) instead of by the engine, which does not know
     *  it. True when the engine is not to run it: a handler cancelled it, or it was a Forge command. */
    static boolean fireCommandEvent(String sender, String line) {
        if (line == null || line.trim().isEmpty()) return false;
        String[] words = line.trim().split(" ");
        ICommand c = BY_NAME.get(words[0]);
        if (c == null) c = BY_NAME.get(words[0].toLowerCase(java.util.Locale.ROOT));
        net.minecraft.entity.player.EntityPlayer p = Events.playerNamed(sender);
        net.minecraft.command.ICommandSender who = p;
        if (who == null) return false;
        String[] args = java.util.Arrays.copyOfRange(words, 1, words.length);
        // (Events.post: a Lua listener cancelled the command before Forge's handlers saw it, so only those that take
        // cancelled events run, and the command does not unless one of them un-cancels it)
        if (c == null) {
            ICommand engine = ENGINE.computeIfAbsent(words[0].toLowerCase(java.util.Locale.ROOT), EngineCommand::new);
            return Events.post(new net.minecraftforge.event.CommandEvent(engine, who, args));
        }
        net.minecraftforge.event.CommandEvent ev = new net.minecraftforge.event.CommandEvent(c, who, args);
        if (Events.post(ev)) return true;
        if (ev.getException() != null) { Host.logThrowable(ev.getException()); return true; }
        try {
            if (c.checkPermission(Peers.server(), who)) c.execute(Peers.server(), who, ev.getParameters());
            else who.sendMessage(new net.minecraft.util.text.TextComponentTranslation("commands.generic.permission"));
        } catch (net.minecraft.command.CommandException e) {
            net.minecraft.util.text.TextComponentTranslation m = new net.minecraft.util.text.TextComponentTranslation(e.getMessage(), e.getErrorObjects());
            m.getStyle().setColor(net.minecraft.util.text.TextFormatting.RED);
            who.sendMessage(m);
        } catch (Throwable t) {
            Host.log(1, "forge: /" + c.getName() + " failed: " + t);
            Host.logThrowable(t);
        }
        return true;
    }
}

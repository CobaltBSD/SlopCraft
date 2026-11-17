/* FluidEvents - net.minecraftforge.fluids.FluidEvent on the one bus the front ends share. Forge posts every FluidEvent
 * on MinecraftForge.EVENT_BUS (FluidEvent.fireEvent: a FluidTank tied to a tile entity fills or drains, a mod's own
 * motion or spill), where every mod's handler hears it. Here a Lua mod's tank fires it on the engine's bus (mods.h
 * MOD_EV_FLUID_*), which GameEvents.dispatchMore posts on Forge's as the FluidEvent it is (post, below); a Java mod's
 * FluidTank posts on Forge's bus, where the listener below hands it to the engine's for the Lua handlers (nFire), the
 * Forge handlers having heard it already. An event the engine posted here is not handed back. */
package slopcraft.forge;

import net.minecraft.nbt.JsonToNBT;
import net.minecraft.nbt.NBTTagCompound;
import net.minecraft.util.math.BlockPos;
import net.minecraft.world.World;
import net.minecraftforge.common.MinecraftForge;
import net.minecraftforge.fluids.FluidEvent;
import net.minecraftforge.fluids.FluidRegistry;
import net.minecraftforge.fluids.FluidStack;
import net.minecraftforge.fml.common.eventhandler.EventPriority;
import net.minecraftforge.fml.common.eventhandler.SubscribeEvent;

public final class FluidEvents {
    private FluidEvents() {}

    /** forge_ext.c: the event on the engine's bus for the Lua handlers (mods_fire, MOD_EV_FLUID_MOTION + kind) */
    static native void nFire(int kind, int dim, boolean remote, int x, int y, int z, String fluid, int amount, String tag,
                             int evAmount);

    /** the kinds, in mods.h's order from MOD_EV_FLUID_MOTION */
    static final int MOTION = 0, FILLING = 1, DRAINING = 2, SPILLED = 3;

    /** an event the engine is posting on Forge's bus: not handed back to it */
    private static FluidEvent posting;
    private static boolean started;

    public static synchronized void start() {
        if (started) return;
        started = true;
        MinecraftForge.EVENT_BUS.register(new Listener());
    }

    /** GameEvents.dispatchMore: a Lua mod's FluidEvent (the tank, a Lua object, is null to Java) */
    static boolean post(int kind, World w, int x, int y, int z, String fluid, int amount, String tag, int evAmount) {
        FluidStack fs = fluid == null ? null : FluidRegistry.getFluidStack(fluid, amount);
        if (fs != null && tag != null && !tag.isEmpty()) {
            try { fs.tag = JsonToNBT.getTagFromJson(tag); } catch (Exception e) { /* a tag the engine wrote: always valid */ }
        }
        BlockPos pos = new BlockPos(x, y, z);
        FluidEvent e;
        switch (kind) {
        case MOTION: e = new FluidEvent.FluidMotionEvent(fs, w, pos); break;
        case FILLING: e = new FluidEvent.FluidFillingEvent(fs, w, pos, null, evAmount); break;
        case DRAINING: e = new FluidEvent.FluidDrainingEvent(fs, w, pos, null, evAmount); break;
        default: e = new FluidEvent.FluidSpilledEvent(fs, w, pos); break;
        }
        FluidEvent outer = posting;
        posting = e;
        try {
            return Events.post(e);
        } finally {
            posting = outer;
        }
    }

    public static final class Listener {
        /** after every Forge handler (one bus: the Lua handlers, on the engine's, come last) */
        @SubscribeEvent(priority = EventPriority.LOWEST, receiveCanceled = true)
        public void on(FluidEvent e) {
            if (e == posting) return;
            int kind = e instanceof FluidEvent.FluidFillingEvent ? FILLING : e instanceof FluidEvent.FluidDrainingEvent ? DRAINING
                     : e instanceof FluidEvent.FluidSpilledEvent ? SPILLED : MOTION;
            int amount = e instanceof FluidEvent.FluidFillingEvent ? ((FluidEvent.FluidFillingEvent) e).getAmount()
                       : e instanceof FluidEvent.FluidDrainingEvent ? ((FluidEvent.FluidDrainingEvent) e).getAmount() : 0;
            FluidStack fs = e.getFluid();
            World w = e.getWorld();
            BlockPos p = e.getPos();
            NBTTagCompound tag = fs != null ? fs.tag : null;
            try {
                nFire(kind, w != null ? w.provider.getDimension() : 0, w != null && w.isRemote, p != null ? p.getX() : 0,
                      p != null ? p.getY() : 0, p != null ? p.getZ() : 0, fs != null && fs.getFluid() != null ? fs.getFluid().getName() : null,
                      fs != null ? fs.amount : 0, tag != null ? tag.toString() : null, amount);
            } catch (UnsatisfiedLinkError ule) {
                // a layer without the engine (the jar's own tests): Forge's bus is the only one
            }
        }
    }
}

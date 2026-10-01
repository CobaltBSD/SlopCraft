/* net.minecraft.entity.passive.EntityVillager, bridged: villagers, their careers and their trades are the engine's
 * (src/mobs_passive2.c), so the table of vanilla trades Forge's VillagerRegistry copies into its careers is here
 * in shape only - one empty list per career, six professions - and a mod's VillagerCareer starts from no vanilla
 * trades. A view of an engine villager has the engine's profession; the rest of vanilla's members not written here
 * (its AI tasks, which the view's constructor adds as vanilla's does, its sounds, its inventory, its trading state)
 * run as vanilla's own bodies (java/tools/Transplant.java, "stubs" in transplant-classes.txt). */
package net.minecraft.entity.passive;

public class EntityVillager extends net.minecraft.entity.EntityAgeable
        implements net.minecraft.entity.INpc, net.minecraft.entity.IMerchant {
    /* vanilla's logger, which its trade lists log through (access$000: a mod's career with a bad trade, Ice and Fire's) */
    private static final org.apache.logging.log4j.Logger LOGGER = org.apache.logging.log4j.LogManager.getLogger();
    /* vanilla's data parameter and inventory, which vanilla's bodies of the rest of this class read */
    private static final net.minecraft.network.datasync.DataParameter<Integer> PROFESSION =
        net.minecraft.network.datasync.EntityDataManager.createKey(EntityVillager.class, net.minecraft.network.datasync.DataSerializers.VARINT);
    private final net.minecraft.inventory.InventoryBasic villagerInventory = new net.minecraft.inventory.InventoryBasic("Items", false, 8);

    public EntityVillager(net.minecraft.world.World worldIn) { this(worldIn, 0); }

    public EntityVillager(net.minecraft.world.World worldIn, int professionId) {
        super(worldIn);
        this.setProfession(professionId);
        this.setSize(0.6F, 1.95F);
        ((net.minecraft.pathfinding.PathNavigateGround) this.getNavigator()).setBreakDoors(true);
        this.setCanPickUpLoot(true);
    }

    protected void entityInit() {
        super.entityInit();
        this.dataManager.register(PROFESSION, 0);
    }

    /* the profession: an engine villager's own (its trades and skin follow it), else vanilla's data parameter */
    public int getProfession() {
        if (!sc_bound || world == null) return sc_vanilla_getProfession();
        return slopcraft.forge.Engine.entityInt(this, "villager.profession", false, 0);
    }
    private int sc_vanilla_getProfession() { return 0; }

    public void setProfession(int professionId) {
        sc_vanilla_setProfession(professionId);
        if (sc_bound && world != null) slopcraft.forge.Engine.entityInt(this, "villager.profession", true, professionId);
    }
    private void sc_vanilla_setProfession(int professionId) {}

    public net.minecraftforge.fml.common.registry.VillagerRegistry.VillagerProfession getProfessionForge() {
        if (!sc_bound || world == null) return sc_vanilla_getProfessionForge();
        net.minecraftforge.fml.common.registry.VillagerRegistry.VillagerProfession p =
            net.minecraftforge.fml.common.registry.VillagerRegistry.getById(getProfession());
        return p != null ? p : net.minecraftforge.fml.common.registry.VillagerRegistry.getById(0);
    }
    private net.minecraftforge.fml.common.registry.VillagerRegistry.VillagerProfession sc_vanilla_getProfessionForge() { return null; }

    /** Forge's hook for VillagerRegistry.VanillaTrades: [profession][career][level][] */
    public static ITradeList[][][][] GET_TRADES_DONT_USE() {
        int[] careers = {4, 2, 1, 3, 2, 1};     // farmer, librarian, priest, smith, butcher, nitwit
        ITradeList[][][][] t = new ITradeList[careers.length][][][];
        for (int p = 0; p < careers.length; p++) {
            t[p] = new ITradeList[careers[p]][][];
            for (int c = 0; c < careers[p]; c++) t[p][c] = new ITradeList[0][];
        }
        return t;
    }
}

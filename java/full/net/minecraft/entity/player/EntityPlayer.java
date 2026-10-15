/* net.minecraft.entity.player.EntityPlayer, bridged (see Entity for the view model). The player's inventory and
 * everything it carries are the engine's; openGui goes through FML's network handler to the mod's IGuiHandler,
 * exactly as it does in Forge, and the container that handler returns is shown by the engine. */
package net.minecraft.entity.player;

import com.mojang.authlib.GameProfile;
import net.minecraft.world.World;

public abstract class EntityPlayer extends net.minecraft.entity.EntityLivingBase {
    /* vanilla's static state, in vanilla's order (vanilla's own bodies of the rest of the class register and read it) */
    public static final net.minecraft.entity.ai.attributes.IAttribute REACH_DISTANCE =
        new net.minecraft.entity.ai.attributes.RangedAttribute(null, "generic.reachDistance", 5.0D, 0.0D, 1024.0D).setShouldWatch(true);
    private static final net.minecraft.network.datasync.DataParameter<Float> ABSORPTION =
        net.minecraft.network.datasync.EntityDataManager.createKey(EntityPlayer.class, net.minecraft.network.datasync.DataSerializers.FLOAT);
    private static final net.minecraft.network.datasync.DataParameter<Integer> PLAYER_SCORE =
        net.minecraft.network.datasync.EntityDataManager.createKey(EntityPlayer.class, net.minecraft.network.datasync.DataSerializers.VARINT);
    protected static final net.minecraft.network.datasync.DataParameter<Byte> PLAYER_MODEL_FLAG =
        net.minecraft.network.datasync.EntityDataManager.createKey(EntityPlayer.class, net.minecraft.network.datasync.DataSerializers.BYTE);
    protected static final net.minecraft.network.datasync.DataParameter<Byte> MAIN_HAND =
        net.minecraft.network.datasync.EntityDataManager.createKey(EntityPlayer.class, net.minecraft.network.datasync.DataSerializers.BYTE);
    protected static final net.minecraft.network.datasync.DataParameter<net.minecraft.nbt.NBTTagCompound> LEFT_SHOULDER_ENTITY =
        net.minecraft.network.datasync.EntityDataManager.createKey(EntityPlayer.class, net.minecraft.network.datasync.DataSerializers.COMPOUND_TAG);
    protected static final net.minecraft.network.datasync.DataParameter<net.minecraft.nbt.NBTTagCompound> RIGHT_SHOULDER_ENTITY =
        net.minecraft.network.datasync.EntityDataManager.createKey(EntityPlayer.class, net.minecraft.network.datasync.DataSerializers.COMPOUND_TAG);

    private GameProfile gameProfile;
    public InventoryPlayer inventory;
    /** the engine player's abilities, read again each time the view is refreshed (sc_refreshPlayer) */
    public PlayerCapabilities capabilities = new PlayerCapabilities();

    public EntityPlayer(World worldIn, GameProfile gameProfileIn) {
        super(worldIn);
        this.gameProfile = gameProfileIn;
        this.inventory = new InventoryPlayer(this);
        // vanilla's: the player's own container is open when no other is (mods set windowId on openContainer)
        try { this.inventoryContainer = new net.minecraft.inventory.ContainerPlayer(this.inventory, worldIn == null || !worldIn.isRemote, this); }
        catch (Throwable t) { slopcraft.forge.Host.log(1, "forge: the player's ContainerPlayer: " + t); }
        this.openContainer = this.inventoryContainer;
    }

    /** a view made without a profile (slopcraft.forge.Peers) gets the engine player's name and UUID */
    public GameProfile getGameProfile() {
        if ((gameProfile == null || !getUniqueID().equals(gameProfile.getId())) && sc_bound) {
            String name = slopcraft.forge.Engine.entityName(this);
            gameProfile = new GameProfile(getUniqueID(), name == null ? "Player" : name);
        }
        return gameProfile;
    }

    public String getName() { return getGameProfile() != null ? getGameProfile().getName() : "Player"; }

    /** vanilla's: a player's team is by its name */
    public net.minecraft.scoreboard.Team getTeam() { return world == null ? null : world.getScoreboard().getPlayersTeam(getName()); }

    /** ICommandSender: the engine's permission level for this player (its op level, the host's cheats) */
    public boolean canUseCommand(int permLevel, String commandName) {
        if (world != null && world.isRemote) return false;
        return slopcraft.forge.Engine.permLevel(this) >= permLevel;
    }

    public net.minecraft.util.math.BlockPos getPosition() { return new net.minecraft.util.math.BlockPos(posX, posY + 0.5D, posZ); }
    public net.minecraft.world.World getEntityWorld() { return world; }
    public net.minecraft.server.MinecraftServer getServer() { return slopcraft.forge.Peers.server(); }

    public net.minecraft.util.text.ITextComponent getDisplayName() {
        net.minecraft.util.text.TextComponentString c = new net.minecraft.util.text.TextComponentString(getName());
        c.getStyle().setInsertion(getName());
        return c;
    }

    /** a chat line to this player (the engine sends it, or shows it on the client) */
    public void sendMessage(net.minecraft.util.text.ITextComponent component) { slopcraft.forge.Engine.chat(this, component, false); }

    public void sendStatusMessage(net.minecraft.util.text.ITextComponent chatComponent, boolean actionBar) {
        slopcraft.forge.Engine.chat(this, chatComponent, actionBar);
    }

    /** slopcraft.forge.Peers, after sc_pull: the selected hotbar slot and the abilities */
    public final void sc_refreshPlayer() {
        if (!sc_bound || world == null) return;
        inventory.currentItem = sc_heldSlot;
        refreshAbilities(slopcraft.forge.Engine.abilities(this));
    }

    /** the same straight after a pull (slopcraft.forge.Peers.player), from the abilities the pull read with the rest */
    public final void sc_refreshPlayerPulled() {
        if (!sc_bound || world == null) return;
        inventory.currentItem = sc_heldSlot;
        double[] v = sc_lastPull;
        if (v == null || v.length < 66 || v[54] == 0) return;
        capabilities.isCreativeMode = v[55] != 0;
        capabilities.isFlying = v[56] != 0;
        capabilities.allowFlying = v[57] != 0;
        capabilities.disableDamage = v[58] != 0;
        capabilities.allowEdit = v[59] != 0;
        experienceLevel = (int) (float) v[62]; experience = (float) v[63]; experienceTotal = (int) (float) v[64];
        sc_gameType = (int) (float) v[65];
    }

    private void refreshAbilities(float[] a) {
        if (a == null) return;
        capabilities.isCreativeMode = a[0] != 0;
        capabilities.isFlying = a[1] != 0;
        capabilities.allowFlying = a[2] != 0;
        capabilities.disableDamage = a[3] != 0;
        capabilities.allowEdit = a[4] != 0;
        if (a.length >= 10) { experienceLevel = (int) a[7]; experience = a[8]; experienceTotal = (int) a[9]; }
        if (a.length >= 11) sc_gameType = (int) a[10];
    }

    /* ---- experience: the engine player's */
    public int xpBarCap() {
        if (this.experienceLevel >= 30) return 112 + (this.experienceLevel - 30) * 9;
        return this.experienceLevel >= 15 ? 37 + (this.experienceLevel - 15) * 5 : 7 + this.experienceLevel * 2;
    }

    public void addExperienceLevel(int levels) {
        slopcraft.forge.Engine.xpLevel(this, levels);
        this.experienceLevel = Math.max(0, this.experienceLevel + levels);
    }

    /** an enchantment paid for: the levels go, as vanilla's onEnchant takes them */
    public void onEnchant(net.minecraft.item.ItemStack enchantedItem, int cost) { addExperienceLevel(-cost); }

    public int getPermissionLevel() { return slopcraft.forge.Engine.permLevel(this); }

    public boolean isCreative() { return capabilities.isCreativeMode; }
    /** the engine player's game type (0 survival, 1 creative, 2 adventure, 3 spectator) */
    public int sc_gameType;
    public boolean isSpectator() { return sc_gameType == 3; }

    /** a screen the mod's code closes: the client's goes (the engine's window), and the player's own container is open */
    public void closeScreen() {
        if (world != null && world.isRemote) slopcraft.forge.Guis.display(null);
        this.openContainer = this.inventoryContainer;
    }

    public static java.util.UUID getUUID(GameProfile profile) {
        java.util.UUID u = profile.getId();
        return u != null ? u : getOfflineUUID(profile.getName());
    }

    public static java.util.UUID getOfflineUUID(String username) {
        return java.util.UUID.nameUUIDFromBytes(("OfflinePlayer:" + username).getBytes(java.nio.charset.StandardCharsets.UTF_8));
    }

    public float getDigSpeed(net.minecraft.block.state.IBlockState state, net.minecraft.util.math.BlockPos pos) {
        net.minecraft.item.ItemStack s = getHeldItemMainhand();
        float f = s.isEmpty() ? 1.0F : s.getDestroySpeed(state);
        return net.minecraftforge.event.ForgeEventFactory.getBreakSpeed(this, state, f, pos);
    }

    /** vanilla's EntityPlayer.canAttackPlayer by the teams (the engine's scoreboard), and EntityPlayerMP's
     *  canPlayersAttack before it on a server: the server's pvp setting */
    public boolean canAttackPlayer(EntityPlayer other) {
        if (world != null && !world.isRemote) {
            int[] s = slopcraft.forge.Engine.serverInfo();
            if (s != null && s[0] != 0 && s[2] == 0) return false;
        }
        net.minecraft.scoreboard.Team team = this.getTeam();
        net.minecraft.scoreboard.Team team1 = other == null ? null : other.getTeam();
        if (team == null) return true;
        return !team.isSameTeam(team1) || team.getAllowFriendlyFire();
    }

    /* ---- the recipe book: EntityPlayerMP's (RecipeBookServer.add / remove), the engine player's book, which the
     * engine sends as SPacketRecipeBook; EntityPlayer's own (a client's) does nothing, as vanilla's */
    public void unlockRecipes(java.util.List<net.minecraft.item.crafting.IRecipe> p_192021_1_) {
        if (world == null || world.isRemote || p_192021_1_ == null) return;
        java.util.List<String> names = new java.util.ArrayList<>();
        for (net.minecraft.item.crafting.IRecipe r : p_192021_1_) {
            if (r == null || r.isDynamic()) continue;
            net.minecraft.util.ResourceLocation rl = net.minecraft.item.crafting.CraftingManager.REGISTRY.getNameForObject(r);
            if (rl != null) names.add(rl.toString());
        }
        slopcraft.forge.Engine.recipes(this, names.toArray(new String[0]), true);
    }
    public void unlockRecipes(net.minecraft.util.ResourceLocation[] p_193102_1_) {
        java.util.List<net.minecraft.item.crafting.IRecipe> list = new java.util.ArrayList<>();
        if (p_193102_1_ != null) for (net.minecraft.util.ResourceLocation rl : p_193102_1_) list.add(net.minecraft.item.crafting.CraftingManager.getRecipe(rl));
        unlockRecipes(list);
    }
    public void resetRecipes(java.util.List<net.minecraft.item.crafting.IRecipe> p_192022_1_) {
        if (world == null || world.isRemote || p_192022_1_ == null) return;
        java.util.List<String> names = new java.util.ArrayList<>();
        for (net.minecraft.item.crafting.IRecipe r : p_192022_1_) {
            net.minecraft.util.ResourceLocation rl = r == null ? null : net.minecraft.item.crafting.CraftingManager.REGISTRY.getNameForObject(r);
            if (rl != null) names.add(rl.toString());
        }
        slopcraft.forge.Engine.recipes(this, names.toArray(new String[0]), false);
    }

    /* ---- EntityPlayer's rules, over the engine's player */
    /** vanilla: a player allowed to edit may; one in adventure mode only with a stack that says it can */
    public boolean canPlayerEdit(net.minecraft.util.math.BlockPos pos, net.minecraft.util.EnumFacing facing, net.minecraft.item.ItemStack stack) {
        if (capabilities.allowEdit) return true;
        if (stack == null || stack.isEmpty()) return false;
        net.minecraft.block.Block block = world.getBlockState(pos.offset(facing.getOpposite())).getBlock();
        return stack.canPlaceOn(block) || stack.canEditBlocks();
    }

    public boolean isAllowEdit() { return capabilities.allowEdit; }

    public void sendPlayerAbilities() {
        slopcraft.forge.Engine.setAbilities(this, (capabilities.isFlying ? 1 : 0) | (capabilities.allowFlying ? 2 : 0)
                                                  | (capabilities.disableDamage ? 4 : 0) | (capabilities.allowEdit ? 8 : 0));
    }

    public float getEyeHeight() { return isSneaking() ? 1.54F : 1.62F; }

    public boolean addItemStackToInventory(net.minecraft.item.ItemStack stack) { return inventory.addItemStackToInventory(stack); }

    /** the stack thrown from the player's eyes, as vanilla's dropItem(stack, dropAround, traceItem) */
    public net.minecraft.entity.item.EntityItem dropItem(net.minecraft.item.ItemStack droppedItem, boolean dropAround, boolean traceItem) {
        if (droppedItem == null || droppedItem.isEmpty()) return null;
        double y = posY - 0.30000001192092896D + (double) getEyeHeight();
        net.minecraft.entity.item.EntityItem e = new net.minecraft.entity.item.EntityItem(world, posX, y, posZ, droppedItem);
        e.setPickupDelay(40);
        if (dropAround) {
            float f = rand.nextFloat() * 0.5F, f1 = rand.nextFloat() * ((float) Math.PI * 2F);
            e.motionX = (double) (-net.minecraft.util.math.MathHelper.sin(f1) * f);
            e.motionZ = (double) (net.minecraft.util.math.MathHelper.cos(f1) * f);
            e.motionY = 0.20000000298023224D;
        } else {
            float f2 = 0.3F;
            float s = net.minecraft.util.math.MathHelper.sin(rotationPitch * 0.017453292F), c = net.minecraft.util.math.MathHelper.cos(rotationPitch * 0.017453292F);
            float sy = net.minecraft.util.math.MathHelper.sin(rotationYaw * 0.017453292F), cy = net.minecraft.util.math.MathHelper.cos(rotationYaw * 0.017453292F);
            float f3 = rand.nextFloat() * ((float) Math.PI * 2F), f4 = 0.02F * rand.nextFloat();
            e.motionX = (double) (-sy * c * f2) + Math.cos((double) f3) * (double) f4;
            e.motionY = (double) (-s * f2 + 0.1F) + (double) ((rand.nextFloat() - rand.nextFloat()) * 0.1F);
            e.motionZ = (double) (cy * c * f2) + Math.sin((double) f3) * (double) f4;
        }
        if (!world.isRemote) world.spawnEntity(e);
        return e;
    }

    public net.minecraft.entity.item.EntityItem dropItem(net.minecraft.item.ItemStack itemStackIn, boolean unused) { return dropItem(itemStackIn, false, unused); }

    private net.minecraft.util.FoodStats sc_food;
    public net.minecraft.util.FoodStats getFoodStats() {
        if (sc_food == null) sc_food = new slopcraft.forge.PlayerFood(this);
        return sc_food;
    }
    public void addExhaustion(float exhaustion) { if (!capabilities.disableDamage && !world.isRemote) getFoodStats().addExhaustion(exhaustion); }
    public boolean canEat(boolean ignoreHunger) { return (ignoreHunger || getFoodStats().needFood()) && !capabilities.disableDamage; }
    public boolean shouldHeal() { return getHealth() > 0.0F && getHealth() < getMaxHealth(); }

    private final net.minecraft.util.CooldownTracker sc_cooldowns = new net.minecraft.util.CooldownTracker();
    public net.minecraft.util.CooldownTracker getCooldownTracker() { return sc_cooldowns; }

    public void addExperience(int amount) { slopcraft.forge.Engine.xp(this, amount); }

    public boolean canHarvestBlock(net.minecraft.block.state.IBlockState state) {
        if (state.getMaterial().isToolNotRequired()) return true;
        net.minecraft.item.ItemStack s = getHeldItemMainhand();
        return !s.isEmpty() && s.canHarvestBlock(state);
    }

    /* ---- statistics: a server's player counts in the engine's table of that player (src/stats.c, which also
     * moves the stat criteria's scores and sends SPacketStatistics), as EntityPlayerMP.addStat does through its
     * StatisticsManagerServer; a client's player counts nothing, as EntityPlayerSP's only passes independent stats
     * to EntityPlayer's, which is empty */
    public void addStat(net.minecraft.stats.StatBase stat) { addStat(stat, 1); }
    public void addStat(net.minecraft.stats.StatBase stat, int amount) {
        if (stat != null && world != null && !world.isRemote) slopcraft.forge.Engine.stat(this, stat.statId, slopcraft.forge.Engine.STAT_ADD, amount);
    }
    public void takeStat(net.minecraft.stats.StatBase stat) {
        if (stat != null && world != null && !world.isRemote) slopcraft.forge.Engine.stat(this, stat.statId, slopcraft.forge.Engine.STAT_TAKE, 0);
    }
    /** vanilla's: the generic.luck attribute, the engine's (the luck and unluck effects, a mod's modifiers) */
    public float getLuck() {
        net.minecraft.entity.ai.attributes.IAttributeInstance a = getEntityAttribute(net.minecraft.entity.SharedMonsterAttributes.LUCK);
        return a == null ? 0.0F : (float) a.getAttributeValue();
    }
    /** the player's main hand option: the client's own, the one a server's player sent (CPacketClientSettings), the
     *  MAIN_HAND data parameter of another player on a client */
    public net.minecraft.util.EnumHandSide getPrimaryHand() {
        int[] s = slopcraft.forge.Engine.playerState(this);
        if (s != null) return s[0] != 0 ? net.minecraft.util.EnumHandSide.RIGHT : net.minecraft.util.EnumHandSide.LEFT;
        return this.dataManager.get(MAIN_HAND) == 0 ? net.minecraft.util.EnumHandSide.LEFT : net.minecraft.util.EnumHandSide.RIGHT;
    }
    public String getDisplayNameString() { return getName(); }

    /* ---- the attack cooldown, the score and the skin parts: the engine player's */
    /** vanilla's, over the engine's ticksSinceLastSwing (what a sword's swing reset and the ticks since counted) */
    public float getCooledAttackStrength(float adjustTicks) {
        if (sc_bound && world != null) this.ticksSinceLastSwing = (int) slopcraft.forge.Sim.prop(this, "player.swing_ticks", false, 0);
        return net.minecraft.util.math.MathHelper.clamp(((float) this.ticksSinceLastSwing + adjustTicks) / this.getCooldownPeriod(), 0.0F, 1.0F);
    }
    public void resetCooldown() {
        this.ticksSinceLastSwing = 0;
        if (sc_bound && world != null) slopcraft.forge.Sim.prop(this, "player.swing_ticks", true, 0);
    }
    /** the score the death screen shows (PLAYER_SCORE) */
    public int getScore() { return sc_bound && world != null ? (int) slopcraft.forge.Sim.prop(this, "player.score", false, 0) : this.dataManager.get(PLAYER_SCORE); }
    public void setScore(int scoreIn) {
        if (sc_bound && world != null) slopcraft.forge.Sim.prop(this, "player.score", true, scoreIn);
        else this.dataManager.set(PLAYER_SCORE, scoreIn);
    }
    public void addScore(int scoreIn) { setScore(getScore() + scoreIn); }
    /** vanilla's: the part's bit in PLAYER_MODEL_FLAG, the player's skin customisation */
    public boolean isWearing(EnumPlayerModelParts part) {
        int parts = sc_bound && world != null ? (int) slopcraft.forge.Sim.prop(this, "player.skin_parts", false, 0) : this.dataManager.get(PLAYER_MODEL_FLAG);
        return (parts & part.getPartMask()) == part.getPartMask();
    }

    /* ---- sleeping: the engine player's (src/glue.c), read into vanilla's fields when asked, so vanilla's own bodies
     * that read them (getBedOrientationInDegrees) see the engine's bed too */
    private int sleepTimer;
    private void sc_syncSleep() {
        int[] s = slopcraft.forge.Engine.playerState(this);
        if (s == null) return;
        this.sleeping = s[1] != 0;
        this.sleepTimer = s[2];
        if (s[6] != 0) this.bedLocation = new net.minecraft.util.math.BlockPos(s[3], s[4], s[5]);
    }
    public boolean isPlayerSleeping() { sc_syncSleep(); return this.sleeping; }
    public boolean isPlayerFullyAsleep() { sc_syncSleep(); return this.sleeping && this.sleepTimer >= 100; }
    public int getSleepTimer() { sc_syncSleep(); return this.sleepTimer; }

    /** Forge's EntityPlayer.trySleep: PlayerSleepInBedEvent, then the bed's own direction (Block.getBedDirection, a
     *  mod's bed included), then the engine's checks and sleep (and on a server EntityPlayerMP's SPacketUseBed) */
    public EntityPlayer.SleepResult trySleep(net.minecraft.util.math.BlockPos bedLocation) {
        EntityPlayer.SleepResult ret = net.minecraftforge.event.ForgeEventFactory.onPlayerSleepInBed(this, bedLocation);
        if (ret != null) return ret;
        if (!sc_bound || bedLocation == null) return EntityPlayer.SleepResult.OTHER_PROBLEM;
        int facing = -1;
        try {
            if (world.isBlockLoaded(bedLocation)) {
                net.minecraft.block.state.IBlockState state = world.getBlockState(bedLocation);
                net.minecraft.util.EnumFacing f = state.getBlock().getBedDirection(state, world, bedLocation);
                if (f != null) facing = f.getIndex();
            }
        } catch (RuntimeException e) { /* a block without a facing: the engine reads the bed there itself */ }
        int r = slopcraft.forge.Engine.sleep(this, bedLocation.getX(), bedLocation.getY(), bedLocation.getZ(), facing);
        sc_syncSleep();
        EntityPlayer.SleepResult[] v = EntityPlayer.SleepResult.values();
        return r >= 0 && r < v.length ? v[r] : EntityPlayer.SleepResult.OTHER_PROBLEM;
    }

    /** EntityPlayer.wakeUpPlayer (Forge's PlayerWakeUpEvent is the engine's to post); on a server EntityPlayerMP's:
     *  the leave-bed animation and the player's new position sent */
    public void wakeUpPlayer(boolean immediately, boolean updateWorldFlag, boolean setSpawn) {
        slopcraft.forge.Engine.wake(this, immediately, setSpawn);
        sc_syncSleep();
    }

    /** Forge's per-dimension spawn: the overworld's is the engine player's (it respawns there), the others vanilla's map */
    public net.minecraft.util.math.BlockPos getBedLocation(int dimension) {
        if (dimension == 0) {
            int[] s = slopcraft.forge.Engine.playerState(this);
            if (s != null) { this.spawnPos = s[7] != 0 ? new net.minecraft.util.math.BlockPos(s[8], s[9], s[10]) : null; this.spawnForced = s[11] != 0; }
            return this.spawnPos;
        }
        return spawnChunkMap.get(dimension);
    }
    public boolean isSpawnForced(int dimension) {
        if (dimension == 0) { getBedLocation(0); return this.spawnForced; }
        Boolean forced = spawnForcedMap.get(dimension);
        return forced != null && forced;
    }
    public net.minecraft.util.SoundCategory getSoundCategory() { return net.minecraft.util.SoundCategory.PLAYERS; }
    public void playSound(net.minecraft.util.SoundEvent soundIn, float volume, float pitch) {
        world.playSound(this, posX, posY, posZ, soundIn, getSoundCategory(), volume, pitch);
    }

    @Override
    public net.minecraft.item.ItemStack getHeldItem(net.minecraft.util.EnumHand hand) {
        return hand == net.minecraft.util.EnumHand.OFF_HAND ? inventory.getStackInSlot(40) : inventory.getCurrentItem();
    }

    public void setHeldItem(net.minecraft.util.EnumHand hand, net.minecraft.item.ItemStack stack) {
        if (hand == net.minecraft.util.EnumHand.OFF_HAND) inventory.setInventorySlotContents(40, stack);
        else if (InventoryPlayer.isHotbar(inventory.currentItem)) inventory.setInventorySlotContents(inventory.currentItem, stack);
    }

    /** EntityEquipmentSlot -> the inventory slot vanilla keeps it in */
    private int sc_slotOf(net.minecraft.inventory.EntityEquipmentSlot slot) {
        switch (slot) {
            case MAINHAND: return inventory.currentItem;
            case OFFHAND: return 40;
            default: return 36 + slot.getIndex();
        }
    }

    public net.minecraft.item.ItemStack getItemStackFromSlot(net.minecraft.inventory.EntityEquipmentSlot slot) {
        return inventory.getStackInSlot(sc_slotOf(slot));
    }

    public void setItemStackToSlot(net.minecraft.inventory.EntityEquipmentSlot slot, net.minecraft.item.ItemStack stack) {
        inventory.setInventorySlotContents(sc_slotOf(slot), stack);
    }

    public Iterable<net.minecraft.item.ItemStack> getArmorInventoryList() {
        java.util.List<net.minecraft.item.ItemStack> l = new java.util.ArrayList<>(4);
        for (int i = 36; i < 40; i++) l.add(inventory.getStackInSlot(i));
        return l;
    }

    @Override public boolean hasCapability(net.minecraftforge.common.capabilities.Capability<?> capability, net.minecraft.util.EnumFacing facing) { return super.hasCapability(capability, facing); }
    /* vanilla's (and Forge's) initialised state the transplanted bodies read - the generated constructor sets none of it */
    protected java.util.HashMap<Integer, net.minecraft.util.math.BlockPos> spawnChunkMap = new java.util.HashMap<>();
    protected java.util.HashMap<Integer, Boolean> spawnForcedMap = new java.util.HashMap<>();
    protected net.minecraft.inventory.InventoryEnderChest enderChest = new net.minecraft.inventory.InventoryEnderChest();
    protected float speedInAir = 0.02F;
    private net.minecraft.item.ItemStack itemStackMainHand = net.minecraft.item.ItemStack.EMPTY;
    private final java.util.Collection<net.minecraft.util.text.ITextComponent> prefixes = new java.util.LinkedList<>();
    private final java.util.Collection<net.minecraft.util.text.ITextComponent> suffixes = new java.util.LinkedList<>();

    /** vanilla's, and the engine's player respawns there too (Twilight Forest's portal, a mod's bed); Forge's
     *  setSpawnChunk comes here for the overworld, which is the only dimension the engine respawns in */
    public void setSpawnPoint(net.minecraft.util.math.BlockPos pos, boolean forced) {
        sc_vanilla_setSpawnPoint(pos, forced);
        if (sc_bound && world != null && !world.isRemote)
            slopcraft.forge.Sim.spawnPoint(this, pos, forced);
    }
    private void sc_vanilla_setSpawnPoint(net.minecraft.util.math.BlockPos pos, boolean forced) {}

    /* Forge's EntityPlayer: the item handlers are over the whole inventory (a charm of life found anywhere in it) */
    private net.minecraftforge.items.IItemHandler playerMainHandler, playerEquipmentHandler, playerJoinedHandler;
    @Override @SuppressWarnings("unchecked")
    public <T> T getCapability(net.minecraftforge.common.capabilities.Capability<T> capability, net.minecraft.util.EnumFacing facing) {
        if (capability == net.minecraftforge.items.CapabilityItemHandler.ITEM_HANDLER_CAPABILITY && inventory != null) {
            if (playerJoinedHandler == null) {
                playerMainHandler = new net.minecraftforge.items.wrapper.PlayerMainInvWrapper(inventory);
                playerEquipmentHandler = new net.minecraftforge.items.wrapper.CombinedInvWrapper(
                    new net.minecraftforge.items.wrapper.PlayerArmorInvWrapper(inventory), new net.minecraftforge.items.wrapper.PlayerOffhandInvWrapper(inventory));
                playerJoinedHandler = new net.minecraftforge.items.wrapper.PlayerInvWrapper(inventory);
            }
            if (facing == null) return (T) playerJoinedHandler;
            else if (facing.getAxis().isVertical()) return (T) playerMainHandler;
            else if (facing.getAxis().isHorizontal()) return (T) playerEquipmentHandler;
        }
        return super.getCapability(capability, facing);
    }

    public Iterable<net.minecraft.item.ItemStack> getHeldEquipment() {
        return java.util.Arrays.asList(getHeldItemMainhand(), getHeldItemOffhand());
    }

    public void openGui(Object mod, int modGuiId, World world, int x, int y, int z) {
        slopcraft.forge.Guis.open(this, mod, modGuiId, world, x, y, z);
    }
}

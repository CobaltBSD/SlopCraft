/* The client half: the mob's renderer and the models for the items and the block.
 *
 * RenderingRegistry.registerEntityRenderingHandler is the Forge call that binds a renderer to an entity class;
 * this one borrows vanilla's iron golem model and gives it the mod's own skin, which is what the Lua mod's
 * model/texture pair does too. */
package com.example.coppercraft;

import net.minecraft.client.model.ModelIronGolem;
import net.minecraft.client.renderer.entity.Render;
import net.minecraft.client.renderer.entity.RenderLiving;
import net.minecraft.client.renderer.entity.RenderManager;
import net.minecraft.entity.Entity;
import net.minecraft.util.ResourceLocation;
import net.minecraftforge.fml.client.registry.IRenderFactory;
import net.minecraftforge.fml.client.registry.RenderingRegistry;

public class ClientProxy extends CommonProxy {
    private static final ResourceLocation SKIN =
            new ResourceLocation(Coppercraft.MODID, "textures/entity/copper_golem.png");

    @Override
    public String side() { return "client"; }

    @Override
    public void preInit() {
        CopperClient.clientInit();
        RenderingRegistry.registerEntityRenderingHandler(EntityCopperGolem.class, new IRenderFactory<EntityCopperGolem>() {
            @Override
            public Render<EntityCopperGolem> createRenderFor(RenderManager manager) {
                return new RenderLiving<EntityCopperGolem>(manager, new ModelIronGolem(), 0.5F) {
                    @Override
                    protected ResourceLocation getEntityTexture(EntityCopperGolem entity) { return SKIN; }
                };
            }
        });
    }
}

package com.example.coretest;

import java.util.Map;

import net.minecraftforge.fml.relauncher.IFMLLoadingPlugin;

/** the coremod: FML makes it before any mod class loads and registers its transformer */
@IFMLLoadingPlugin.Name("CoreTest")
@IFMLLoadingPlugin.SortingIndex(1001)
public class CorePlugin implements IFMLLoadingPlugin {
    static boolean injected;

    @Override public String[] getASMTransformerClass() { return new String[] {"com.example.coretest.Transformer"}; }
    @Override public String getModContainerClass() { return null; }
    @Override public String getSetupClass() { return null; }
    @Override public void injectData(Map<String, Object> data) { injected = true; }
    @Override public String getAccessTransformerClass() { return null; }
}

/* Forge 1.12.2 API, written from scratch for SlopCraft. Coremods (class transformers) are not supported. */
package net.minecraftforge.fml.relauncher;

import java.lang.annotation.*;
import java.util.Map;

public interface IFMLLoadingPlugin {
    String[] getASMTransformerClass();
    String getModContainerClass();
    String getSetupClass();
    void injectData(Map<String, Object> data);
    String getAccessTransformerClass();

    @Retention(RetentionPolicy.RUNTIME) @Target(ElementType.TYPE) @interface TransformerExclusions { String[] value() default ""; }
    @Retention(RetentionPolicy.RUNTIME) @Target(ElementType.TYPE) @interface MCVersion { String value() default ""; }
    @Retention(RetentionPolicy.RUNTIME) @Target(ElementType.TYPE) @interface Name { String value() default ""; }
    @Retention(RetentionPolicy.RUNTIME) @Target(ElementType.TYPE) @interface SortingIndex { int value() default 0; }
}

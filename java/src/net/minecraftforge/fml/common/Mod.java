/* Forge 1.12.2 API, written from scratch for SlopCraft. */
package net.minecraftforge.fml.common;

import java.lang.annotation.*;
import net.minecraftforge.fml.relauncher.Side;

@Retention(RetentionPolicy.RUNTIME)
@Target(ElementType.TYPE)
public @interface Mod {
    String modid();
    String name() default "";
    String version() default "";
    String dependencies() default "";
    boolean useMetadata() default false;
    boolean clientSideOnly() default false;
    boolean serverSideOnly() default false;
    String acceptedMinecraftVersions() default "";
    String acceptableRemoteVersions() default "";
    String acceptableSaveVersions() default "";
    String certificateFingerprint() default "";
    String modLanguage() default "java";
    String modLanguageAdapter() default "";
    boolean canBeDeactivated() default false;
    String guiFactory() default "";
    String updateJSON() default "";
    String[] customProperties() default {};

    @Retention(RetentionPolicy.RUNTIME) @Target(ElementType.METHOD) @interface EventHandler {}
    @Retention(RetentionPolicy.RUNTIME) @Target(ElementType.FIELD) @interface Instance { String value() default ""; String owner() default ""; }
    @Retention(RetentionPolicy.RUNTIME) @Target(ElementType.FIELD) @interface Metadata { String value() default ""; String owner() default ""; }
    @Retention(RetentionPolicy.RUNTIME) @Target(ElementType.TYPE) @interface InstanceFactory {}
    @Retention(RetentionPolicy.RUNTIME) @Target(ElementType.TYPE) @interface EventBusSubscriber {
        Side[] value() default {Side.CLIENT, Side.SERVER};
        String modid() default "";
    }
}

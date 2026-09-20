/* Forge 1.12.2 API, written from scratch for SlopCraft. The annotations are accepted; members are not stripped. */
package net.minecraftforge.fml.common;

import java.lang.annotation.*;

public final class Optional {
    private Optional() {}
    @Retention(RetentionPolicy.RUNTIME) @Target(ElementType.TYPE) public @interface InterfaceList { Interface[] value(); }
    @Retention(RetentionPolicy.RUNTIME) @Target(ElementType.TYPE) @Repeatable(InterfaceList.class) public @interface Interface { String iface(); String modid(); boolean striprefs() default false; }
    @Retention(RetentionPolicy.RUNTIME) @Target(ElementType.METHOD) public @interface Method { String modid(); }
}

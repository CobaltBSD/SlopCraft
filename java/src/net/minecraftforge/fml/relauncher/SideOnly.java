/* Forge 1.12.2 API, written from scratch for SlopCraft. SlopCraft is a combined client + integrated server, so
 * nothing is stripped. */
package net.minecraftforge.fml.relauncher;

import java.lang.annotation.*;

@Retention(RetentionPolicy.RUNTIME)
@Target({ElementType.TYPE, ElementType.FIELD, ElementType.METHOD, ElementType.CONSTRUCTOR})
public @interface SideOnly {
    Side value();
}

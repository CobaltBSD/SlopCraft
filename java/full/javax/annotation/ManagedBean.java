/* javax.annotation.ManagedBean - one of the common annotations (JSR 250) Java 8 has and Java 11 dropped: Forge 1.12 mods and
 * the libraries they bring (Mixin's transformer delegation) were built against Java 8 and name them. */
package javax.annotation;

import java.lang.annotation.*;

@Retention(RetentionPolicy.RUNTIME)
@Target({ElementType.TYPE})
public @interface ManagedBean {
    String value() default "";
}

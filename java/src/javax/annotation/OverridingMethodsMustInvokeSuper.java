/* JSR-305's @OverridingMethodsMustInvokeSuper, which vanilla and Forge annotate their API with. The annotation's own jar (com.google.code.findbugs
 * :jsr305) is a Forge library the shim does not ship; an annotation a class file names but the JVM cannot find is
 * simply ignored at run time, so this only has to exist for source to compile against the shim. */
package javax.annotation;

import java.lang.annotation.*;

@Documented
@Retention(RetentionPolicy.RUNTIME)
public @interface OverridingMethodsMustInvokeSuper {}

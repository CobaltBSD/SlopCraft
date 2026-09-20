/* log4j 2 MarkerManager API subset, written from scratch for SlopCraft. */
package org.apache.logging.log4j;

public final class MarkerManager {
    public static Marker getMarker(final String name) { return () -> name; }
}

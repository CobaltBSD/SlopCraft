/* Forge 1.12.2 API, written from scratch for SlopCraft. */
package net.minecraftforge.fml.common.eventhandler;

public class Event {
    public enum Result { DENY, DEFAULT, ALLOW }

    private boolean isCanceled;
    private Result result = Result.DEFAULT;
    private EventPriority phase;

    public Event() {}

    /* cached per class: the annotations are looked up through the hierarchy like Forge's EventSubscriptionTransformer */
    private static final java.util.Map<Class<?>, Boolean> CANCELABLE = new java.util.concurrent.ConcurrentHashMap<>();
    private static final java.util.Map<Class<?>, Boolean> HAS_RESULT = new java.util.concurrent.ConcurrentHashMap<>();

    private static boolean annotated(Class<?> c, Class<? extends java.lang.annotation.Annotation> a, java.util.Map<Class<?>, Boolean> cache) {
        Boolean b = cache.get(c);
        if (b == null) {
            boolean r = false;
            for (Class<?> k = c; k != null && k != Object.class && !r; k = k.getSuperclass()) r = k.isAnnotationPresent(a);
            cache.put(c, b = r);
        }
        return b;
    }

    public boolean isCancelable() { return annotated(getClass(), Cancelable.class, CANCELABLE); }
    public boolean isCanceled() { return isCanceled; }
    public void setCanceled(boolean cancel) {
        if (!isCancelable()) throw new UnsupportedOperationException("Attempted to call Event#setCanceled() on a non-cancelable event of type: " + getClass().getCanonicalName());
        isCanceled = cancel;
    }
    public boolean hasResult() { return annotated(getClass(), HasResult.class, HAS_RESULT); }
    public Result getResult() { return result; }
    public void setResult(Result value) { result = value; }
    public ListenerList getListenerList() { return new ListenerList(); }
    public EventPriority getPhase() { return phase; }
    public void setPhase(EventPriority value) {
        if (value == null) throw new NullPointerException("setPhase argument must not be null");
        int prev = phase == null ? -1 : phase.ordinal();
        if (prev >= value.ordinal()) throw new IllegalArgumentException("Attempted to set event phase to " + value + " when already " + phase);
        phase = value;
    }
}

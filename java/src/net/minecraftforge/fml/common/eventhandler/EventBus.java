/* Forge 1.12.2 EventBus, written from scratch for SlopCraft with reflection instead of ASM-generated listeners.
 * @SubscribeEvent methods (public, one Event parameter) of an object - or the static ones of a Class - receive every
 * posted event assignable to their parameter type, HIGHEST priority first, registration order within a priority.
 * A generic listener (RegistryEvent.Register<Block>) only gets events whose getGenericType() matches. A listener that
 * throws is logged with its mod and the mod's listeners are removed, instead of propagating to the game. */
package net.minecraftforge.fml.common.eventhandler;

import java.lang.reflect.*;
import java.util.*;
import net.minecraftforge.fml.common.Loader;
import net.minecraftforge.fml.common.ModContainer;

public class EventBus implements IEventExceptionHandler {
    private static int nextId;
    final int busID = nextId++;
    private final String name;

    static final class Listener {
        final Object target;
        final Method method;
        final Class<?> eventType;
        final Type genericType;   /* the <T> of a GenericEvent listener, or null */
        final EventPriority priority;
        final boolean receiveCanceled;
        final ModContainer owner;
        final long order;
        final IEventListener direct;
        Listener(Object target, Method m, Class<?> type, Type gen, EventPriority p, boolean rc, ModContainer owner, long order, IEventListener direct) {
            this.target = target; method = m; eventType = type; genericType = gen; priority = p; receiveCanceled = rc; this.owner = owner; this.order = order; this.direct = direct;
        }
    }

    private final List<Listener> listeners = new ArrayList<>();
    private final Map<Class<?>, Listener[]> cache = new HashMap<>();
    private final Set<Object> registered = Collections.newSetFromMap(new IdentityHashMap<>());
    private long order;
    private IEventExceptionHandler exceptionHandler = this;

    public EventBus() { this("EventBus"); }
    public EventBus(String name) { this.name = name; }
    public EventBus(IEventExceptionHandler handler) { this(); exceptionHandler = handler; }

    public synchronized void register(Object target) {
        if (target == null || !registered.add(target)) return;
        boolean isStatic = target instanceof Class;
        Class<?> cls = isStatic ? (Class<?>) target : target.getClass();
        ModContainer owner = Loader.instance().activeModContainer();
        Set<String> seen = new HashSet<>();
        int found = 0;
        for (Method m : cls.getMethods()) {
            if (Modifier.isStatic(m.getModifiers()) != isStatic) continue;
            SubscribeEvent sub = findSubscribe(cls, m);
            if (sub == null) continue;
            Class<?>[] params = m.getParameterTypes();
            if (params.length != 1 || !Event.class.isAssignableFrom(params[0])) {
                slopcraft.forge.Host.log(1, "[" + name + "] method " + m + " has @SubscribeEvent but does not take exactly one Event argument");
                continue;
            }
            if (!seen.add(m.getName() + Arrays.toString(params))) continue;
            Type gen = null;
            if (IGenericEvent.class.isAssignableFrom(params[0])) {
                Type t = m.getGenericParameterTypes()[0];
                if (t instanceof ParameterizedType) {
                    Type a = ((ParameterizedType) t).getActualTypeArguments()[0];
                    if (a instanceof ParameterizedType) a = ((ParameterizedType) a).getRawType();
                    if (a instanceof Class) gen = a;
                }
            }
            m.setAccessible(true);
            listeners.add(new Listener(isStatic ? null : target, m, params[0], gen, sub.priority(), sub.receiveCanceled(), owner, order++, null));
            found++;
        }
        if (found > 0) changed();
    }

    /** SlopCraft: whether posting an event of class c would reach a listener - how the engine knows it can skip
     *  making an event nobody listens to (the terrain events it would otherwise post for every chunk) */
    public boolean hasListeners(Class<?> c) { return listenersFor(c).length > 0; }

    /** SlopCraft: bumped whenever any bus's listeners change, so a caller can cache what hasListeners said */
    public static volatile int sc_generation;

    private void changed() {
        cache.clear();
        sc_generation++;
    }

    /* @SubscribeEvent on the method or on the method it overrides */
    private static SubscribeEvent findSubscribe(Class<?> cls, Method m) {
        SubscribeEvent s = m.getAnnotation(SubscribeEvent.class);
        if (s != null) return s;
        for (Class<?> c = cls.getSuperclass(); c != null && c != Object.class; c = c.getSuperclass()) {
            try {
                Method o = c.getDeclaredMethod(m.getName(), m.getParameterTypes());
                s = o.getAnnotation(SubscribeEvent.class);
                if (s != null) return s;
            } catch (NoSuchMethodException ignored) {}
        }
        return null;
    }

    /* SlopCraft addition for lambda-style listeners (Forge 1.13 API shape; used by the loader itself) */
    public synchronized <T extends Event> void addListener(EventPriority p, boolean receiveCanceled, Class<T> type, java.util.function.Consumer<T> fn) {
        listeners.add(new Listener(null, null, type, null, p, receiveCanceled, Loader.instance().activeModContainer(), order++, e -> fn.accept(type.cast(e))));
        changed();
    }

    public synchronized void unregister(Object target) {
        if (!registered.remove(target)) return;
        listeners.removeIf(l -> l.target == target || (target instanceof Class && l.target == null && l.method != null && l.method.getDeclaringClass() == target));
        changed();
    }

    public synchronized void unregisterMod(ModContainer mod) {
        if (listeners.removeIf(l -> l.owner == mod)) changed();
    }

    /* synchronized: the chunk mesher's threads post BiomeEvent's colour events while the game's threads post theirs */
    private synchronized Listener[] listenersFor(Class<?> c) {
        Listener[] a = cache.get(c);
        if (a != null) return a;
        List<Listener> l = new ArrayList<>();
        for (Listener x : listeners) if (x.eventType.isAssignableFrom(c)) l.add(x);
        l.sort((x, y) -> x.priority != y.priority ? x.priority.compareTo(y.priority) : Long.compare(x.order, y.order));
        a = l.toArray(new Listener[0]);
        cache.put(c, a);
        return a;
    }

    public boolean post(Event event) {
        Listener[] ls = listenersFor(event.getClass());
        Type gen = event instanceof IGenericEvent ? ((IGenericEvent<?>) event).getGenericType() : null;
        EventPriority phase = null;
        for (Listener l : ls) {
            if (l.genericType != null && gen != null && l.genericType != gen) continue;
            if (event.isCanceled() && !l.receiveCanceled) continue;
            if (phase != l.priority) {
                phase = l.priority;
                try { event.setPhase(phase); } catch (IllegalArgumentException ignored) {}
            }
            ModContainer prev = Loader.instance().activeModContainer();
            if (l.owner != null) Loader.instance().setActiveModContainer(l.owner);
            try {
                if (l.direct != null) l.direct.invoke(event);
                else l.method.invoke(l.target, event);
            } catch (Throwable t) {
                Throwable cause = t instanceof InvocationTargetException ? t.getCause() : t;
                exceptionHandler.handleException(this, event, new IEventListener[0], 0, cause);
                if (l.owner != null) {
                    slopcraft.forge.Host.disableMod(l.owner, "event handler " + (l.method != null ? l.method.getDeclaringClass().getName() + "." + l.method.getName() : "?") + " threw on " + event.getClass().getName(), cause);
                    unregisterMod(l.owner);
                    return post2(event, ls, l);
                }
            } finally {
                Loader.instance().setActiveModContainer(prev);
            }
        }
        return event.isCancelable() && event.isCanceled();
    }

    /* the listener list changed while posting: carry on with the listeners after the failed one */
    private boolean post2(Event event, Listener[] ls, Listener failed) {
        boolean after = false;
        Type gen = event instanceof IGenericEvent ? ((IGenericEvent<?>) event).getGenericType() : null;
        for (Listener l : ls) {
            if (l == failed) { after = true; continue; }
            boolean still;
            synchronized (this) { still = listeners.contains(l); }
            if (!after || !still) continue;
            if (l.genericType != null && gen != null && l.genericType != gen) continue;
            if (event.isCanceled() && !l.receiveCanceled) continue;
            try {
                if (l.direct != null) l.direct.invoke(event);
                else l.method.invoke(l.target, event);
            } catch (Throwable t) {
                slopcraft.forge.Host.logThrowable(t instanceof InvocationTargetException ? t.getCause() : t);
            }
        }
        return event.isCancelable() && event.isCanceled();
    }

    public void handleException(EventBus bus, Event event, IEventListener[] listeners, int index, Throwable throwable) {
        slopcraft.forge.Host.log(1, "Exception caught during firing event " + event.getClass().getName() + ":");
        slopcraft.forge.Host.logThrowable(throwable);
    }

    public void shutdown() {}
}

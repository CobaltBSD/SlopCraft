/* forge_fml.inc - FML's plumbing that is neither drawing nor the registries' first fill (included by forge_ext.c, whose
 * statics it shares; fgmisc):
 *
 *   ChunkDataEvent      the chunk's whole compound to slopcraft.forge.ChunkData as the engine reads and writes it
 *                       (world.c g_mods_chunk_data_hook through mods.c), and its Chunk views' capabilities in
 *                       Level.ForgeCaps
 *   GameSettings        Minecraft.gameSettings' fields and option calls over the engine's options (slopcraft.forge.Fml)
 *   LWJGL input         Keyboard's and Mouse's event queues filled and read as LWJGL's are (game.c g_forge_input_hook),
 *                       Mouse.setCursorPosition / setGrabbed
 *   MissingMappings     RegistryEvent.MissingMappings for a world's missing blocks and items (game.c, world.c)
 *   handshake           the Forge mods' part of FML's handshake: their list, their NetworkModHolders' checks
 *   the engine's own    what mods reach on vanilla's classes that are the engine here (the game loop, the camera, the
 *                       post-processing group, the hand's equip animation, the server's chunk map and entity tracker)
 *
 * Each part says which of Forge's classes it stands for. */

void nbt_remove(Nbt *c, const char *name);   /* entity.c */

/* ------------------------------------------------------------------ ChunkDataEvent (slopcraft.forge.ChunkData)
 * AnvilChunkLoader / ChunkIOProvider: Load after the chunk's entities are in, Save before the compound is written. A
 * chunk's compound is tens of kilobytes, so it crosses only while a handler listens for the event; a chunk whose view
 * has capabilities sends or gets only its Level.ForgeCaps. ChunkData.mask says which (it caches the answer per
 * generation of Forge's bus). */
static jclass g_cd_cls;
static jmethodID m_cd_mask, m_cd_load, m_cd_save, m_cd_unload;

/* dst's children replaced by src's (src emptied and freed): a handler's compound written back into the engine's */
static void cd_take_children(Nbt *dst, Nbt *src) {
    for (int i = 0; i < dst->count; i++) nbt_free(dst->children[i]);
    free(dst->children);
    dst->children = src->children;
    dst->count = src->count;
    src->children = NULL;
    src->count = 0;
    nbt_free(src);
}

static void forge_chunk_data(World *w, int cx, int cz, Nbt *root, int op) {
    JNIEnv *env = fj_get_env();
    if (!env || !g_cd_cls) return;
    jint mask = (*env)->CallStaticIntMethod(env, g_cd_cls, m_cd_mask);
    if (fj_check(env, "ChunkData.mask")) return;
    if (op == 2) {   /* Chunk.onUnload: the view the world keeps goes */
        if (mask & 8)
            (*env)->CallStaticVoidMethod(env, g_cd_cls, m_cd_unload, w->dimension, w->is_remote ? JNI_TRUE : JNI_FALSE, cx, cz);
        fj_check(env, "ChunkData.unload");
        return;
    }
    if (w->is_remote || !root) return;   /* the client's chunks come from packets, not from AnvilChunkLoader */
    Nbt *level = nbt_get(root, "Level");
    if (op == 0) {
        const Nbt *caps = level ? nbt_get(level, "ForgeCaps") : NULL;
        if (!(mask & 1) && !((mask & 4) && caps)) return;
        jbyteArray a = NULL;
        if (mask & 1) a = fj_nbt_to_java(env, root);
        else {   /* only the capabilities' state, as {Level: {ForgeCaps}} */
            size_t n = 0;
            uint8_t *d = nbt_serialize(caps, &n);
            Nbt *stub = nbt_new(TAG_COMPOUND, ""), *lv = nbt_add(stub, nbt_new(TAG_COMPOUND, "Level"));
            Nbt *copy = d ? nbt_parse(d, n) : NULL;
            free(d);
            if (copy) { free(copy->name); copy->name = xstrdup("ForgeCaps"); nbt_add(lv, copy); }
            a = fj_nbt_to_java(env, stub);
            nbt_free(stub);
        }
        (*env)->CallStaticVoidMethod(env, g_cd_cls, m_cd_load, w->dimension, cx, cz, a);
        fj_check(env, "ChunkData.load");
        if (a) (*env)->DeleteLocalRef(env, a);
        return;
    }
    /* op 1: the save; a view's capabilities are asked for whenever views are kept */
    if (!(mask & 2) && !(mask & 8)) return;
    jbyteArray a = (mask & 2) ? fj_nbt_to_java(env, root) : NULL;
    jbyteArray r = (jbyteArray)(*env)->CallStaticObjectMethod(env, g_cd_cls, m_cd_save, w->dimension, cx, cz, a);
    if (a) (*env)->DeleteLocalRef(env, a);
    if (fj_check(env, "ChunkData.save") || !r) return;
    Nbt *back = fj_nbt_from_java(env, r);
    (*env)->DeleteLocalRef(env, r);
    if (!back) return;
    if (mask & 2) {
        if (back->type == TAG_COMPOUND && nbt_get(back, "Level")) cd_take_children(root, back);   /* as the handlers left it */
        else nbt_free(back);
    } else {   /* {ForgeCaps}: into the Level the engine wrote */
        Nbt *caps = nbt_get(back, "ForgeCaps");
        if (level && caps) {
            size_t n = 0;
            uint8_t *d = nbt_serialize(caps, &n);
            Nbt *copy = d ? nbt_parse(d, n) : NULL;
            free(d);
            /* [luasys] one ForgeCaps per chunk (Forge's one CapabilityDispatcher): the Java providers' entries join
             * what is there already (the Lua mods' chunk capabilities), each replacing only its own name */
            Nbt *have = nbt_get(level, "ForgeCaps");
            if (copy && have && have->type == TAG_COMPOUND && copy->type == TAG_COMPOUND) {
                for (int i = 0; i < copy->count; i++) {
                    Nbt *e = copy->children[i];
                    if (e->name) nbt_remove(have, e->name);
                    nbt_add(have, e);
                }
                copy->count = 0;
                nbt_free(copy);
            } else if (copy) { free(copy->name); copy->name = xstrdup("ForgeCaps"); nbt_add(level, copy); }
        }
        nbt_free(back);
    }
}

static void install_chunk_data(JNIEnv *env) {
    jclass c = (*env)->FindClass(env, "slopcraft/forge/ChunkData");
    if (!c) { (*env)->ExceptionClear(env); return; }
    g_cd_cls = (jclass)(*env)->NewGlobalRef(env, c);
    (*env)->DeleteLocalRef(env, c);
    m_cd_mask = (*env)->GetStaticMethodID(env, g_cd_cls, "mask", "()I");
    m_cd_load = m_cd_mask ? (*env)->GetStaticMethodID(env, g_cd_cls, "load", "(III[B)V") : NULL;
    m_cd_save = m_cd_load ? (*env)->GetStaticMethodID(env, g_cd_cls, "save", "(III[B)[B") : NULL;
    m_cd_unload = m_cd_save ? (*env)->GetStaticMethodID(env, g_cd_cls, "unload", "(IZII)V") : NULL;
    if (!m_cd_unload) { fj_check(env, "ChunkData"); g_cd_cls = NULL; return; }
    g_mods_forge_chunk_data = forge_chunk_data;
}

/* ------------------------------------------------------------------ RegistryEvent.MissingMappings (slopcraft.forge.Missing)
 * GameData.injectSnapshot, before a world opens (game.c game_load_world, world.c world_missing_read): each registry's
 * missing entries to Forge's own registry and bus, and the mods' answers back into the list. */
static jclass g_missing_cls;
static jmethodID m_missing_post, m_missing_has;

/* world.c: whether Forge has a registry a world saved (RegistryManager.ACTIVE: a mod's own registry is one) */
static int forge_has_registry(const char *name) {
    JNIEnv *env = fj_get_env();
    if (!env || !g_missing_cls) return 0;
    jstring s = fj_str(env, name);
    mods_lock_forge();
    jboolean r = (*env)->CallStaticBooleanMethod(env, g_missing_cls, m_missing_has, s);
    mods_unlock();
    (*env)->DeleteLocalRef(env, s);
    return !fj_check(env, "Missing.has") && r;
}

/* world.c: whether Forge's registry has the entry now (a Forge mod's potion, biome, enchantment, ... or an entry of a
 * mod's own registry) */
static jmethodID m_missing_has_entry;
static int forge_has_registry_entry(const char *registry, const char *name) {
    JNIEnv *env = fj_get_env();
    if (!env || !g_missing_cls || !m_missing_has_entry) return 0;
    jstring a = fj_str(env, registry), b = fj_str(env, name);
    mods_lock_forge();
    jboolean r = (*env)->CallStaticBooleanMethod(env, g_missing_cls, m_missing_has_entry, a, b);
    mods_unlock();
    if (a) (*env)->DeleteLocalRef(env, a);
    if (b) (*env)->DeleteLocalRef(env, b);
    return !fj_check(env, "Missing.hasEntry") && r;
}

static void forge_missing(WorldMissing *m) {
    JNIEnv *env = fj_get_env();
    if (!env || !g_missing_cls || !m) return;
    /* r4: each registry with entries, in the order the entries are in (GameData.injectSnapshot's: world.c) */
    for (int r = 0; r < m->count; r++) {
        const char *rn = m->e[r].registry;
        int n = 0, seen = 0;
        for (int i = 0; i < r && !seen; i++) seen = !strcmp(m->e[i].registry, rn);
        if (seen) continue;
        for (int i = r; i < m->count; i++) if (!strcmp(m->e[i].registry, rn)) n++;
        jclass sc = (*env)->FindClass(env, "java/lang/String");
        jobjectArray names = sc ? (*env)->NewObjectArray(env, n, sc, NULL) : NULL;
        jintArray ids = (*env)->NewIntArray(env, n);
        int *at = xmalloc(sizeof(int) * (size_t)n), k = 0;
        for (int i = r; names && ids && i < m->count; i++) {
            if (strcmp(m->e[i].registry, rn)) continue;
            jstring s = fj_str(env, m->e[i].name);
            (*env)->SetObjectArrayElement(env, names, k, s);
            (*env)->DeleteLocalRef(env, s);
            jint id = m->e[i].id;
            (*env)->SetIntArrayRegion(env, ids, k, 1, &id);
            at[k++] = i;
        }
        jstring reg = fj_str(env, rn);
        jobjectArray ans = names && ids ? (jobjectArray)(*env)->CallStaticObjectMethod(env, g_missing_cls, m_missing_post, reg, names, ids) : NULL;
        if (!fj_check(env, "Missing.post") && ans) {
            for (int j = 0; j < k && j < (*env)->GetArrayLength(env, ans); j++) {
                char a[256];
                jstring s = (jstring)(*env)->GetObjectArrayElement(env, ans, j);
                if (!s || !fj_cstr(env, s, a, sizeof a)) { if (s) (*env)->DeleteLocalRef(env, s); continue; }
                (*env)->DeleteLocalRef(env, s);
                WorldMissingEntry *e = &m->e[at[j]];
                int act = a[0] >= '0' && a[0] <= '4' ? a[0] - '0' : MISSING_DEFAULT;
                /* r4: the Lua mods answered first (mods.c): a Forge handler's DEFAULT leaves their answer standing */
                if (act == MISSING_DEFAULT) continue;
                if (act == MISSING_REMAP) {
                    const char *tab = strchr(a, '\t');
                    if (!tab) continue;
                    snprintf(e->target, sizeof e->target, "%s", tab + 1);
                }
                e->action = act;
            }
        }
        free(at);
        if (ans) (*env)->DeleteLocalRef(env, ans);
        (*env)->DeleteLocalRef(env, reg);
        if (names) (*env)->DeleteLocalRef(env, names);
        if (ids) (*env)->DeleteLocalRef(env, ids);
        if (sc) (*env)->DeleteLocalRef(env, sc);
    }
}

static void install_missing(JNIEnv *env) {
    jclass c = (*env)->FindClass(env, "slopcraft/forge/Missing");
    if (!c) { (*env)->ExceptionClear(env); return; }
    g_missing_cls = (jclass)(*env)->NewGlobalRef(env, c);
    (*env)->DeleteLocalRef(env, c);
    m_missing_post = (*env)->GetStaticMethodID(env, g_missing_cls, "post", "(Ljava/lang/String;[Ljava/lang/String;[I)[Ljava/lang/String;");
    m_missing_has = m_missing_post ? (*env)->GetStaticMethodID(env, g_missing_cls, "has", "(Ljava/lang/String;)Z") : NULL;
    if (!m_missing_has) { fj_check(env, "Missing"); g_missing_cls = NULL; return; }
    g_mods_forge_missing = forge_missing;
    g_world_registry_hook = forge_has_registry;
    m_missing_has_entry = (*env)->GetStaticMethodID(env, g_missing_cls, "hasEntry", "(Ljava/lang/String;Ljava/lang/String;)Z");
    if (m_missing_has_entry) g_world_registry_entry_hook = forge_has_registry_entry;
    else (*env)->ExceptionClear(env);   /* an older jar: only the engine's registries answer */
}

/* ------------------------------------------------------------------ FML's handshake: the Forge mods' part (slopcraft.forge.Handshake)
 * net_fml.c runs the handshake; mods.c puts the Lua mods beside what this answers (g_mods_forge_fml) */
static jclass g_hs_cls;
static jmethodID m_hs_list, m_hs_check, m_hs_vanilla, m_hs_required;

static int hs_mods(FmlMod *out, int max) {
    JNIEnv *env = fj_get_env();
    int n = 0;
    if (!env || !g_hs_cls) return 0;
    mods_lock_forge();
    jobjectArray a = (jobjectArray)(*env)->CallStaticObjectMethod(env, g_hs_cls, m_hs_list);
    mods_unlock();
    if (fj_check(env, "Handshake.modList") || !a) return 0;
    for (jsize i = 0; i < (*env)->GetArrayLength(env, a) && n < max; i++) {
        char line[160];
        jstring s = (jstring)(*env)->GetObjectArrayElement(env, a, i);
        if (s && fj_cstr(env, s, line, sizeof line)) {
            char *tab = strchr(line, '\t');
            if (tab) {
                *tab = 0;
                snprintf(out[n].id, sizeof out[n].id, "%s", line);
                snprintf(out[n].version, sizeof out[n].version, "%s", tab + 1);
                n++;
            }
        }
        if (s) (*env)->DeleteLocalRef(env, s);
    }
    (*env)->DeleteLocalRef(env, a);
    return n;
}

static char *hs_check(const FmlMod *remote, int n, int from_client) {
    JNIEnv *env = fj_get_env();
    if (!env || !g_hs_cls) return NULL;
    jclass sc = (*env)->FindClass(env, "java/lang/String");
    jobjectArray ids = sc ? (*env)->NewObjectArray(env, n, sc, NULL) : NULL;
    jobjectArray vs = sc ? (*env)->NewObjectArray(env, n, sc, NULL) : NULL;
    for (int i = 0; ids && vs && i < n; i++) {
        jstring a = fj_str(env, remote[i].id), b = fj_str(env, remote[i].version);
        (*env)->SetObjectArrayElement(env, ids, i, a);
        (*env)->SetObjectArrayElement(env, vs, i, b);
        (*env)->DeleteLocalRef(env, a);
        (*env)->DeleteLocalRef(env, b);
    }
    char *out = NULL;
    if (ids && vs) {
        mods_lock_forge();
        jstring r = (jstring)(*env)->CallStaticObjectMethod(env, g_hs_cls, m_hs_check, ids, vs, from_client ? JNI_TRUE : JNI_FALSE);
        mods_unlock();
        if (!fj_check(env, "Handshake.check") && r) { out = fj_cstr_dup(env, r); (*env)->DeleteLocalRef(env, r); }
    }
    if (ids) (*env)->DeleteLocalRef(env, ids);
    if (vs) (*env)->DeleteLocalRef(env, vs);
    if (sc) (*env)->DeleteLocalRef(env, sc);
    return out;
}

static int hs_vanilla_ok(int from_client, char *refusing, size_t cap) {
    JNIEnv *env = fj_get_env();
    if (!env || !g_hs_cls) return 1;
    mods_lock_forge();
    jboolean ok = (*env)->CallStaticBooleanMethod(env, g_hs_cls, m_hs_vanilla, from_client ? JNI_TRUE : JNI_FALSE);
    jstring names = ok ? NULL : (jstring)(*env)->CallStaticObjectMethod(env, g_hs_cls, m_hs_required, from_client ? JNI_TRUE : JNI_FALSE);
    mods_unlock();
    if (fj_check(env, "Handshake.vanillaAccepted")) return 1;
    if (names) {
        if (refusing && cap) fj_cstr(env, names, refusing, cap);
        (*env)->DeleteLocalRef(env, names);
    }
    return ok;
}

static const FmlHooks g_forge_fml = {hs_mods, hs_check, hs_vanilla_ok, NULL, NULL};

static void install_handshake(JNIEnv *env) {
    jclass c = (*env)->FindClass(env, "slopcraft/forge/Handshake");
    if (!c) { (*env)->ExceptionClear(env); return; }
    g_hs_cls = (jclass)(*env)->NewGlobalRef(env, c);
    (*env)->DeleteLocalRef(env, c);
    m_hs_list = (*env)->GetStaticMethodID(env, g_hs_cls, "modList", "()[Ljava/lang/String;");
    m_hs_check = m_hs_list ? (*env)->GetStaticMethodID(env, g_hs_cls, "check", "([Ljava/lang/String;[Ljava/lang/String;Z)Ljava/lang/String;") : NULL;
    m_hs_vanilla = m_hs_check ? (*env)->GetStaticMethodID(env, g_hs_cls, "vanillaAccepted", "(Z)Z") : NULL;
    m_hs_required = m_hs_vanilla ? (*env)->GetStaticMethodID(env, g_hs_cls, "required", "(Z)Ljava/lang/String;") : NULL;
    if (!m_hs_required) { fj_check(env, "Handshake"); g_hs_cls = NULL; return; }
    g_mods_forge_fml = &g_forge_fml;
}

/* ------------------------------------------------------------------ GameSettings (slopcraft.forge.Fml, options.h)
 * Minecraft.gameSettings over the engine's options: its fields are read as options.txt has them and written back as
 * options.txt lines (GameSettings.java), and its option calls are the options screens' (gui_options.c). The fields
 * options.txt does not hold are "sc." lines. */
static struct { const char *key; int *field; } FML_TRANSIENT[] = {
    {"sc.hideGUI", &g_options.hide_gui},
    {"sc.thirdPersonView", &g_options.third_person_view},
    {"sc.showDebugInfo", &g_options.show_debug_info},
    {"sc.showDebugProfilerChart", &g_options.show_debug_profiler_chart},
    {"sc.showLagometer", &g_options.show_lagometer},
    {"sc.smoothCamera", &g_options.smooth_camera},
};
#define FML_TRANSIENT_COUNT ((int)(sizeof FML_TRANSIENT / sizeof FML_TRANSIENT[0]))

static jstring JNICALL n_fml_options_text(JNIEnv *env, jclass c) {
    (void)c;
    char *text = options_text(&g_options);
    size_t len = text ? strlen(text) : 0, cap = len + 512;
    char *all = xmalloc(cap);
    memcpy(all, text ? text : "", len);
    for (int i = 0; i < FML_TRANSIENT_COUNT; i++) {
        int v = *FML_TRANSIENT[i].field;
        char num[16];
        snprintf(num, sizeof num, "%d", v);
        int is_int = !strcmp(FML_TRANSIENT[i].key, "sc.thirdPersonView");
        len += (size_t)snprintf(all + len, cap - len, "%s:%s\n", FML_TRANSIENT[i].key, is_int ? num : v ? "true" : "false");
    }
    all[len] = 0;
    jstring r = fj_str(env, all);
    free(all);
    free(text);
    return r;
}

static void JNICALL n_fml_option_set(JNIEnv *env, jclass c, jstring jk, jstring jv) {
    static char v[8192];
    char k[128];
    (void)c;
    if (!fj_cstr(env, jk, k, sizeof k) || !fj_cstr(env, jv, v, sizeof v)) return;
    for (int i = 0; i < FML_TRANSIENT_COUNT; i++) {
        if (strcmp(k, FML_TRANSIENT[i].key)) continue;
        *FML_TRANSIENT[i].field = !strcmp(v, "true") ? 1 : !strcmp(v, "false") ? 0 : atoi(v);
        return;
    }
    if (!strcmp(k, "renderDistance")) {   /* the range loadOptions clamps it to */
        int d = atoi(v);
        snprintf(v, sizeof v, "%d", d < 2 ? 2 : d > 32 ? 32 : d);
    }
    if (options_set(&g_options, k, v)) gui_option_changed(&g_game, k);
}

static jfloat JNICALL n_fml_option_call(JNIEnv *env, jclass c, jint what, jint opt, jfloat value) {
    (void)env; (void)c;
    switch (what) {
    case 0: return gui_option_float(opt);
    case 1: return gui_option_bool(opt) ? 1.0f : 0.0f;
    case 2: gui_option_set_float(&g_game, opt, value); return 0.0f;
    case 3: gui_option_cycle(&g_game, opt, (int)value); return 0.0f;
    default: return 0.0f;
    }
}

static jstring JNICALL n_fml_option_label(JNIEnv *env, jclass c, jint opt) {
    char label[256];
    (void)c;
    gui_option_label(opt, label, sizeof label);
    return fj_str(env, label);
}

/* GameSettings.saveOptions: options.txt, then sendSettingsToServer (CPacketClientSettings while there is a player) */
static void JNICALL n_fml_options_save(JNIEnv *env, jclass c) {
    (void)env; (void)c;
    gui_save_options(&g_game);   /* (which sends the settings itself) */
}

static void JNICALL n_fml_options_send(JNIEnv *env, jclass c) {
    (void)env; (void)c;
    if (g_game.player) net_send_client_settings();
}

/* GameSettings.loadOptions: every "key:value" line of options.txt applied again (nothing reset first, as vanilla's) */
static void JNICALL n_fml_options_load(JNIEnv *env, jclass c) {
    char path[1300];
    size_t len = 0;
    (void)env; (void)c;
    snprintf(path, sizeof path, "%s/options.txt", g_game.game_dir);
    char *text = (char *)file_read(path, &len);
    if (!text) return;
    int rd = g_options.render_distance, gs = g_options.gui_scale;
    for (char *line = text; line && *line;) {
        char *nl = strpbrk(line, "\r\n");
        if (nl) *nl = 0;
        char *colon = strchr(line, ':');
        if (colon) { *colon = 0; options_set(&g_options, line, colon + 1); }
        if (!nl) break;
        line = nl + 1;
        while (*line == '\r' || *line == '\n') line++;
    }
    free(text);
    if (g_options.render_distance < 2) g_options.render_distance = 2;
    if (g_options.render_distance > 32) g_options.render_distance = 32;
    if (g_options.render_distance != rd) gui_option_changed(&g_game, "renderDistance");
    if (g_options.gui_scale != gs) gui_option_changed(&g_game, "guiScale");
}

/* ------------------------------------------------------------------ LWJGL's input queues (org.lwjgl.input stand-ins)
 * game.c's g_forge_input_hook. Display.update fills LWJGL's Keyboard and Mouse buffers with what the window received;
 * Minecraft then reads them event by event (runTickKeyboard / runTickMouse, GuiScreen.handleInput), and whatever it
 * is handling is the event Keyboard.getEventKey and Mouse.getEventButton answer. Here the frame's window events are
 * queued in Java first (op 0), in their order, and taken as the engine handles each (op 1): what a mod's own next()
 * read meanwhile is not handled by the engine. A key and the character it typed are one LWJGL event. Once the events
 * are handled (op 2), a move of the pointer is a move event of its own - one a frame, where LWJGL has one for each
 * motion the window reported - with Forge's MouseEvent in the world, as runTickMouse posts it for every event. */
static jclass g_kb_cls, g_ms_cls;
static jmethodID m_kb_push, m_kb_char, m_kb_take, m_ms_push, m_ms_take;
#define FML_INQ 64
static struct { int seq, kind, queued; } g_inq[FML_INQ];   /* kind 0 none, 1 key, 2 mouse, 3 char joined to a key */
static int g_inq_head, g_inq_count, g_in_seq, g_in_last_key_taken = 1, g_in_last_x = -1, g_in_last_y = -1;

static void fml_pointer(Game *g, int *x, int *y) {
    int px = 0, py = 0;
    if (!game_script_mouse(&px, &py)) plat_get_mouse(&px, &py);
    *x = px;
    *y = g->display_height - 1 - py;   /* LWJGL's window pixels, from the bottom left */
}

static int forge_input(Game *g, const Event *ev, int op) {
    JNIEnv *env = fj_get_env();
    if (!env || !g_kb_cls || !g_ms_cls) return 1;
    if (op == 0) {
        int seq = ++g_in_seq, kind = 0, queued = 0, x, y;
        switch (ev->type) {
        case EV_KEY_DOWN: case EV_KEY_UP:
            kind = 1;
            queued = (*env)->CallStaticBooleanMethod(env, g_kb_cls, m_kb_push, seq, ev->key, ev->type == EV_KEY_DOWN ? JNI_TRUE : JNI_FALSE,
                                                     ev->repeat ? JNI_TRUE : JNI_FALSE);
            break;
        case EV_CHAR:
            kind = (*env)->CallStaticBooleanMethod(env, g_kb_cls, m_kb_char, seq, (jchar)(ev->chr <= 0xFFFF ? ev->chr : 0xFFFD)) ? 3 : 1;
            queued = 1;
            break;
        case EV_MOUSE_DOWN: case EV_MOUSE_UP: case EV_MOUSE_WHEEL:
            kind = 2;
            fml_pointer(g, &x, &y);
            queued = (*env)->CallStaticBooleanMethod(env, g_ms_cls, m_ms_push, seq, ev->type == EV_MOUSE_WHEEL ? -1 : ev->key,
                                                     ev->type == EV_MOUSE_DOWN ? JNI_TRUE : JNI_FALSE, x, y,
                                                     ev->type == EV_MOUSE_WHEEL ? ev->wheel * 120 : 0);
            g_in_last_x = x;
            g_in_last_y = y;
            break;
        default: break;
        }
        if (fj_check(env, "Keyboard / Mouse.sc_push")) queued = 0;
        if (g_inq_count < FML_INQ) {
            int i = (g_inq_head + g_inq_count++) % FML_INQ;
            g_inq[i].seq = seq; g_inq[i].kind = kind; g_inq[i].queued = queued;
        }
        return 1;
    }
    if (op == 1) {
        if (g_inq_count == 0) return 1;
        int i = g_inq_head;
        g_inq_head = (g_inq_head + 1) % FML_INQ;
        g_inq_count--;
        if (!g_inq[i].queued) return 1;
        if (g_inq[i].kind == 3) return g_in_last_key_taken;   /* read with its key's event */
        jint taken = (*env)->CallStaticBooleanMethod(env, g_inq[i].kind == 2 ? g_ms_cls : g_kb_cls,
                                                     g_inq[i].kind == 2 ? m_ms_take : m_kb_take, g_inq[i].seq);
        if (fj_check(env, "Keyboard / Mouse.sc_take")) taken = 1;
        if (g_inq[i].kind == 1) g_in_last_key_taken = taken;
        return taken;
    }
    /* op 2: the pointer's move since the last event */
    g_inq_head = g_inq_count = 0;
    int x, y;
    fml_pointer(g, &x, &y);
    if (g_in_last_x < 0) { g_in_last_x = x; g_in_last_y = y; return 1; }
    if (x == g_in_last_x && y == g_in_last_y) return 1;
    int seq = ++g_in_seq, dx = x - g_in_last_x, dy = y - g_in_last_y;
    g_in_last_x = x;
    g_in_last_y = y;
    if ((*env)->CallStaticBooleanMethod(env, g_ms_cls, m_ms_push, seq, -1, JNI_FALSE, x, y, 0))
        (*env)->CallStaticBooleanMethod(env, g_ms_cls, m_ms_take, seq);
    if (fj_check(env, "Mouse.sc_push")) return 1;
    if (g->world && !g->screen) mods_event_mouse(-1, 0, 0, dx, dy);   /* runTickMouse: postMouseEvent for a move too */
    return 1;
}

/* Mouse.setCursorPosition (LWJGL's pixels, from the bottom left), setGrabbed and isGrabbed */
static void JNICALL n_fml_mouse_set(JNIEnv *env, jclass c, jint x, jint y) {
    (void)env; (void)c;
    int top = g_game.display_height - 1 - y;
    plat_set_mouse(x, top);
    g_in_last_x = x;
    g_in_last_y = y;
}
static void JNICALL n_fml_mouse_grab(JNIEnv *env, jclass c, jboolean grab) {
    (void)env; (void)c;
    plat_grab_mouse(grab ? 1 : 0);
}
static jboolean JNICALL n_fml_mouse_grabbed(JNIEnv *env, jclass c) {
    (void)env; (void)c;
    return g_game.in_game_has_focus ? JNI_TRUE : JNI_FALSE;
}

static void install_input(JNIEnv *env) {
    jclass k = (*env)->FindClass(env, "org/lwjgl/input/Keyboard");
    jclass m = k ? (*env)->FindClass(env, "org/lwjgl/input/Mouse") : NULL;
    if (!k || !m) { (*env)->ExceptionClear(env); return; }
    m_kb_push = (*env)->GetStaticMethodID(env, k, "sc_push", "(IIZZ)Z");
    m_kb_char = m_kb_push ? (*env)->GetStaticMethodID(env, k, "sc_char", "(IC)Z") : NULL;
    m_kb_take = m_kb_char ? (*env)->GetStaticMethodID(env, k, "sc_take", "(I)Z") : NULL;
    m_ms_push = m_kb_take ? (*env)->GetStaticMethodID(env, m, "sc_push", "(IIZIII)Z") : NULL;
    m_ms_take = m_ms_push ? (*env)->GetStaticMethodID(env, m, "sc_take", "(I)Z") : NULL;
    if (!m_ms_take) { fj_check(env, "Keyboard / Mouse queues"); return; }
    g_kb_cls = (jclass)(*env)->NewGlobalRef(env, k);
    g_ms_cls = (jclass)(*env)->NewGlobalRef(env, m);
    (*env)->DeleteLocalRef(env, k);
    (*env)->DeleteLocalRef(env, m);
    g_forge_input_hook = forge_input;
}

/* ------------------------------------------------------------------ the engine's own (slopcraft.forge.Fml)
 * What mods reach on vanilla's classes that are the engine here: Minecraft's game loop, camera and display, the
 * post-processing shader group, the client player's hand, and the server's chunk map, entity tracker and XP orbs. */
#include "../render_world.h"
#include "../render_shader.h"

/* the server's player of that entity id (any world), or NULL */
static ServerPlayer *fml_server_player(int id) {
    for (int i = 0; i < g_server.player_count; i++)
        if (g_server.players[i]->p && g_server.players[i]->p->e.id == id) return g_server.players[i];
    return NULL;
}

/* Minecraft.setRenderViewEntity: the camera's entity (0 the player); the frame loads its shader as it changes */
static void JNICALL n_fml_view_entity(JNIEnv *env, jclass c, jint id) {
    (void)env; (void)c;
    if (ext_client_thread()) rw_set_view_entity(id);
}

/* Minecraft.getRenderViewEntity: the id of the entity the camera looks from */
static jint JNICALL n_fml_view_entity_id(JNIEnv *env, jclass c) {
    (void)env; (void)c;
    if (!ext_client_thread() || !g_game.player) return 0;
    Entity *e = rw_view_entity(g_game.player);
    return e ? e->id : 0;
}

/* Minecraft.shutdown: running = false, the game loop ends after this frame */
static void JNICALL n_fml_shutdown(JNIEnv *env, jclass c) { (void)env; (void)c; g_game.running = 0; }

static void JNICALL n_fml_resize(JNIEnv *env, jclass c, jint w, jint h) {
    (void)env; (void)c;
    if (ext_client_thread()) game_resize(&g_game, w, h);
}

/* Minecraft.getGLMaximumTextureSize: vanilla's probe from 16384 down, by power of two, to what the driver takes; asked
 * of the context once, on the game's thread (-1 with none, as vanilla's loop ends) */
static jint JNICALL n_fml_max_texture(JNIEnv *env, jclass c) {
    static volatile int size;
    (void)env; (void)c;
    if (!size && ext_client_thread()) {
        GLint m = 0;
        glGetIntegerv(GL_MAX_TEXTURE_SIZE, &m);
        int p = 16384;
        while (p > 0 && p > m) p >>= 1;
        size = p > 0 ? p : -1;
    }
    return size ? size : 16384;
}

static jfloat JNICALL n_fml_tick_length(JNIEnv *env, jclass c) { (void)env; (void)c; return g_game.tick_length; }

static jboolean JNICALL n_fml_reduced_debug(JNIEnv *env, jclass c) {
    (void)env; (void)c;
    return rw_reduced_debug(g_game.world) ? JNI_TRUE : JNI_FALSE;
}

/* Minecraft.launchIntegratedServer: settings as Minecraft.java writes them (tab separated), or null */
static void JNICALL n_fml_launch_world(JNIEnv *env, jclass c, jstring folder, jstring name, jstring settings) {
    char f[256], n[256], s[2400];
    (void)c;
    if (!ext_client_thread() || !folder) return;
    fj_cstr(env, folder, f, sizeof f);
    if (name) fj_cstr(env, name, n, sizeof n); else snprintf(n, sizeof n, "%s", f);
    if (!f[0] || strchr(f, '/') || strchr(f, '\\') || strstr(f, "..")) return;   /* a folder of saves/, nothing else */
    if (!settings) { game_request_launch(f, n, NULL); return; }
    fj_cstr(env, settings, s, sizeof s);
    char *field[8] = {0};
    int k = 0;
    for (char *t = s; k < 8; k++) {
        field[k] = t;
        char *tab = strchr(t, '\t');
        if (!tab) { k++; break; }
        *tab = 0;
        t = tab + 1;
    }
    if (k < 7) return;
    WorldSettings ws = {(int64_t)strtoll(field[0], NULL, 10), atoi(field[1]), atoi(field[2]), atoi(field[3]), atoi(field[4]),
                        atoi(field[5]), field[6], k > 7 && field[7] ? field[7] : ""};
    game_request_launch(f, n, &ws);
}

/* EntityRenderer.loadShader / isShaderActive / stopUseShader / getShaderGroup's name (render_post.c): the group there
 * is only where the context has GLSL, as vanilla's (OpenGlHelper.shadersSupported) */
static jboolean JNICALL n_fml_shader_load(JNIEnv *env, jclass c, jstring loc) {
    char l[256];
    (void)c;
    if (!ext_client_thread() || !loc) return JNI_FALSE;
    fj_cstr(env, loc, l, sizeof l);
    return post_load_shader(l) ? JNI_TRUE : JNI_FALSE;
}

static jboolean JNICALL n_fml_shader_active(JNIEnv *env, jclass c) {
    (void)env; (void)c;
    return sg_supported() && post_shader_name() ? JNI_TRUE : JNI_FALSE;
}

static void JNICALL n_fml_shader_stop(JNIEnv *env, jclass c) { (void)env; (void)c; if (ext_client_thread()) post_stop_shader(); }

static jstring JNICALL n_fml_shader_name(JNIEnv *env, jclass c) {
    (void)c;
    const char *n = sg_supported() ? post_shader_name() : NULL;
    return n ? fj_str(env, n) : NULL;
}

/* ItemRenderer.resetEquippedProgress (op 0) / updateEquippedItem (op 1): the engine's ItemRenderer, both hands
 * (render_entities.c) */
static void JNICALL n_fml_equip(JNIEnv *env, jclass c, jint op, jint hand) {
    (void)env; (void)c;
    Player *p = g_game.player;
    if (!ext_client_thread() || !p) return;
    if (op == 0) { item_renderer_reset_equipped(hand ? 1 : 0); return; }
    item_renderer_update_equipped(p);
}

/* PlayerControllerMP.processRightClickBlock with the client's player: the engine's use of the hand's item on the block
 * (player.c: the packet, then the item or the block) - 1 SUCCESS, 0 PASS */
static jint JNICALL n_fml_use_on_block(JNIEnv *env, jclass c, jint hand, jint x, jint y, jint z, jint face, jfloat hx, jfloat hy, jfloat hz) {
    (void)env; (void)c;
    if (!ext_client_thread() || !g_game.player || !g_game.world || face < 0 || face > 5) return 0;
    Vec3d hit = {hx, hy, hz};
    return player_use_item_on_block(g_game.player, x, y, z, (Facing)face, hit, hand ? 1 : 0) ? 1 : 0;
}

static void JNICALL n_fml_advancement_tab(JNIEnv *env, jclass c, jstring id) {
    char s[128];
    (void)c;
    if (!ext_client_thread() || !id) return;
    fj_cstr(env, id, s, sizeof s);
    gui_advancements_select_tab(s);
}

/* PlayerChunkMap / PlayerChunkMapEntry (server_chunks.c sv_chunkmap_op), on the server's thread */
static void JNICALL n_fml_chunk_map(JNIEnv *env, jclass c, jint op, jint dim, jint cx, jint cz, jint player) {
    (void)env; (void)c;
    if (!ext_server_thread()) return;
    World *w = ext_world_of(dim, 0);
    if (w) sv_chunkmap_op(w, op, cx, cz, player ? fml_server_player(player) : NULL);
}

/* EntityTracker.entries and EntityTrackerEntry (server_track.c): op 0 the tracked ids, 1 the players tracking e, 2
 * isVisibleTo, 3 updatePlayerEntity, 4 trackingPlayers.remove */
static jintArray JNICALL n_fml_tracker(JNIEnv *env, jclass c, jint op, jint dim, jint e, jint player) {
    (void)c;
    if (!ext_server_thread()) return NULL;
    World *w = ext_world_of(dim, 0);
    if (!w) return NULL;
    int one, n = 0, *v = &one;
    if (op == 0 || op == 1) {
        v = xmalloc(sizeof(int) * 65536);
        n = op == 0 ? sv_track_ids(w, v, 65536) : sv_track_watchers(w, e, v, 65536);
        if (n < 0) { free(v); return NULL; }
    } else {
        ServerPlayer *sp = fml_server_player(player);
        one = sp ? sv_track_player_op(w, e, sp, op == 2 ? 0 : op == 3 ? 1 : 2) : 0;
        n = 1;
    }
    jintArray a = (*env)->NewIntArray(env, n);
    if (a && n) (*env)->SetIntArrayRegion(env, a, 0, n, (const jint *)v);
    if (v != &one) free(v);
    return a;
}

/* EntityTracker.sendLeashedEntitiesInChunk */
static void JNICALL n_fml_leashed(JNIEnv *env, jclass c, jint dim, jint player, jint cx, jint cz) {
    (void)env; (void)c;
    if (!ext_server_thread()) return;
    World *w = ext_world_of(dim, 0);
    ServerPlayer *sp = fml_server_player(player);
    if (w && sp) sv_track_chunk_sent(sp, w, cx, cz);
}

/* EntityXPOrb.onCollideWithPlayer on the server: the engine's pickup of its orb (mobs_misc.c) */
static void JNICALL n_fml_xp_pickup(JNIEnv *env, jclass c, jint dim, jint orb, jint player) {
    (void)env; (void)c;
    if (!ext_server_thread()) return;
    World *w = ext_world_of(dim, 0);
    Entity *o = w ? world_entity_by_id(w, orb) : NULL;
    ServerPlayer *sp = fml_server_player(player);
    if (o && sp && sp->p && entity_is_type(o, "xp_orb")) xp_orb_tick_pickup(o, &sp->p->e);
}

/* RenderItem.shouldRenderItemIn3D of an item the engine draws: its model's gui3d */
static jboolean JNICALL n_fml_item_gui3d(JNIEnv *env, jclass c, jint item, jint damage) {
    (void)env; (void)c;
    const BakedModel *m = models_get_item(item, damage);
    return m && m->gui_3d ? JNI_TRUE : JNI_FALSE;
}

/* ChunkProviderServer.getLoadedChunkCount */
static jint JNICALL n_fml_loaded_chunks(JNIEnv *env, jclass c, jint dim) {
    (void)env; (void)c;
    World *w = ext_server_thread() ? ext_world_of(dim, 0) : NULL;
    return w ? w->chunk_count : 0;
}

/* ChunkProviderClient.unloadChunk: the client's copy let go as SPacketUnloadChunk lets it go; a world the client shares
 * with its server (none here: the client's worlds are its own) is the server's to unload */
static void JNICALL n_fml_unload_client_chunk(JNIEnv *env, jclass c, jint dim, jint cx, jint cz) {
    (void)env; (void)c;
    if (!ext_client_thread()) return;
    World *w = ext_world_of(dim, 1);
    if (!w || w == sv_world(dim)) return;
    Chunk *ch = world_get_chunk_if_loaded(w, cx, cz);
    if (!ch) return;
    ch->is_modified = 0;
    world_mark_render_dirty(w, cx * 16, 0, cz * 16, cx * 16 + 15, 255, cz * 16 + 15);
    world_unload_chunk(w, cx, cz);
}

static const JNINativeMethod g_fml_natives[] = {
    NM("optionsText", "()Ljava/lang/String;", n_fml_options_text),
    NM("optionSet", "(Ljava/lang/String;Ljava/lang/String;)V", n_fml_option_set),
    NM("optionCall", "(IIF)F", n_fml_option_call),
    NM("optionLabel", "(I)Ljava/lang/String;", n_fml_option_label),
    NM("optionsSave", "()V", n_fml_options_save),
    NM("optionsLoad", "()V", n_fml_options_load),
    NM("optionsSend", "()V", n_fml_options_send),
    NM("mouseSet", "(II)V", n_fml_mouse_set),
    NM("mouseGrab", "(Z)V", n_fml_mouse_grab),
    NM("mouseGrabbed", "()Z", n_fml_mouse_grabbed),
    NM("viewEntity", "(I)V", n_fml_view_entity),
    NM("viewEntityId", "()I", n_fml_view_entity_id),
    NM("shutdown", "()V", n_fml_shutdown),
    NM("resize", "(II)V", n_fml_resize),
    NM("maxTextureSize", "()I", n_fml_max_texture),
    NM("tickLength", "()F", n_fml_tick_length),
    NM("reducedDebug", "()Z", n_fml_reduced_debug),
    NM("launchWorld", "(Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;)V", n_fml_launch_world),
    NM("shaderLoad", "(Ljava/lang/String;)Z", n_fml_shader_load),
    NM("shaderActive", "()Z", n_fml_shader_active),
    NM("shaderStop", "()V", n_fml_shader_stop),
    NM("shaderName", "()Ljava/lang/String;", n_fml_shader_name),
    NM("equip", "(II)V", n_fml_equip),
    NM("useOnBlock", "(IIIIIFFF)I", n_fml_use_on_block),
    NM("advancementTab", "(Ljava/lang/String;)V", n_fml_advancement_tab),
    NM("chunkMap", "(IIIII)V", n_fml_chunk_map),
    NM("tracker", "(IIII)[I", n_fml_tracker),
    NM("xpPickup", "(III)V", n_fml_xp_pickup),
    NM("loadedChunks", "(I)I", n_fml_loaded_chunks),
    NM("itemGui3d", "(II)Z", n_fml_item_gui3d),
    NM("leashedInChunk", "(IIII)V", n_fml_leashed),
    NM("unloadClientChunk", "(III)V", n_fml_unload_client_chunk),
};

/* ------------------------------------------------------------------ install */

static jclass g_fml_cls;
static jmethodID m_fml_win_finished;

/* gui_credits.c's on_finished for the credits a mod showed (GuiWinGame): its onFinished, as sendRespawnPacket runs it */
static void fml_win_finished(Game *g) {
    JNIEnv *env = fj_get_env();
    (void)g;
    if (!env || !g_fml_cls || !m_fml_win_finished) return;
    mods_lock_forge();
    (*env)->CallStaticVoidMethod(env, g_fml_cls, m_fml_win_finished);
    mods_unlock();
    fj_check(env, "Fml.winFinished");
}

static void fml_install(JNIEnv *env) {
    install_chunk_data(env);
    install_input(env);
    install_missing(env);
    install_handshake(env);
    register_on(env, "slopcraft/forge/Fml", g_fml_natives, (int)(sizeof g_fml_natives / sizeof g_fml_natives[0]), &g_fml_cls);
    if (g_fml_cls) {
        m_fml_win_finished = (*env)->GetStaticMethodID(env, g_fml_cls, "winFinished", "()V");
        if (!m_fml_win_finished) fj_check(env, "Fml.winFinished");
    }
}

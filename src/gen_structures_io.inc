/* gen_structures_io.inc - MapGenStructureData / MapGenStructureIO of Minecraft 1.12.2: structure starts saved to
 * <world>/data/<getStructureName()>.dat and read back without being regenerated, so per-piece state (villagers
 * spawned, chests and spawners placed, witches, monument post-processed chunks, ...) survives a reload.
 *
 * Included at the end of gen_structures.c (it needs the Piece / Start / LongMap internals); it is not a separate
 * translation unit. Hooks in gen_structures.c:
 *   sd_init        MapGenStructure.initializeStructureData (recursiveGenerate, generateStructure, generatePositions)
 *   sd_set_start   MapGenStructure.setStructureStart (a new sizeable start, and every start generateStructure touched)
 *   sd_free        (structs_free)
 * and structs_save_data (gen.h) is MapStorage.saveAllData for this generator's structures, called on every world save.
 *
 * The vanilla MapStorage is shared by all dimensions (WorldServerMulti.init uses the overworld's), so every file lives
 * in <world>/data; each structure name belongs to exactly one dimension's generator, so one generator owning its
 * files is equivalent.
 *
 * MapGenStructureData keeps a tag per start; setStructureStart replaces it with a fresh writeStructureComponentsToNBT.
 * Here an entry keeps either the tag read from the file (untouched until setStructureStart) or the Start itself,
 * which is serialised when the file is written. A start only changes inside generateStructure (addComponentParts,
 * notifyPostProcessAt, the monument rebuild), which always ends with setStructureStart, so the tag written is the one
 * vanilla would hold.
 *
 * NBTTagCompound is a java.util.HashMap: the Features compound, and every compound in the file, is written in HashMap
 * iteration order of its keys (String.hashCode buckets, insertion order within a bucket, table growth replayed from the
 * insertion history, and a bucket of 9 or more keys in a table of 64 or more ordered as Java 8's red-black tree bin
 * orders it), and a reloaded Features compound is walked in that order when the starts are put back into the
 * structure map, as initializeStructureData does. */

/* ================================================================== java.util.HashMap iteration order */
/* java_string_hash / java_hashmap_order(_keys) live in nbt.c (NBTTagCompound writes every compound in this order) */
#define jstr_hash java_string_hash
#define jhm_order java_hashmap_order
/* NBTTagCompound.write order: reorders every compound in the tree (children taken as the insertion order) */
static void nbt_java_order(Nbt *t) {
    if (!t) return;
    if (t->type == TAG_COMPOUND && t->count > 1) {
        int n = t->count;
        int32_t *h = xmalloc(sizeof(int32_t) * (size_t)n);
        int *perm = xmalloc(sizeof(int) * (size_t)n);
        Nbt **old = xmalloc(sizeof(Nbt *) * (size_t)n);
        const char **names = xmalloc(sizeof(char *) * (size_t)n);
        for (int i = 0; i < n; i++) { h[i] = jstr_hash(t->children[i]->name); old[i] = t->children[i]; names[i] = old[i]->name; }
        java_hashmap_order_keys(h, names, n, perm);
        for (int i = 0; i < n; i++) t->children[i] = old[perm[i]];
        free(names);
        free(old);
        free(perm);
        free(h);
    }
    if (t->type == TAG_COMPOUND || t->type == TAG_LIST)
        for (int i = 0; i < t->count; i++) nbt_java_order(t->children[i]);
}

/* ================================================================== NBT helpers (NBTTagCompound getters) */
static void io_append(Nbt *parent, Nbt *child) {
    parent->children = xrealloc(parent->children, sizeof(Nbt *) * (size_t)(parent->count + 1));
    parent->children[parent->count++] = child;
}
static void io_int(Nbt *c, const char *k, int v) {
    Nbt *t = nbt_new(TAG_INT, k);
    t->v.i = v;
    io_append(c, t);
}
static void io_bool(Nbt *c, const char *k, int v) {
    Nbt *t = nbt_new(TAG_BYTE, k);
    t->v.i = v ? 1 : 0;
    io_append(c, t);
}
static void io_byte(Nbt *c, const char *k, int v) {
    Nbt *t = nbt_new(TAG_BYTE, k);
    t->v.i = (int8_t)v;
    io_append(c, t);
}
static void io_str(Nbt *c, const char *k, const char *s) {
    Nbt *t = nbt_new(TAG_STRING, k);
    free(t->str);
    t->str = xstrdup(s ? s : "");
    io_append(c, t);
}
/* StructureBoundingBox.toNBTTagIntArray */
static Nbt *io_bb_tag(const char *k, const SBB *b) {
    Nbt *t = nbt_new(TAG_INT_ARRAY, k);
    t->ints = xmalloc(sizeof(int32_t) * 6);
    t->count = 6;
    t->ints[0] = b->x0; t->ints[1] = b->y0; t->ints[2] = b->z0;
    t->ints[3] = b->x1; t->ints[4] = b->y1; t->ints[5] = b->z1;
    return t;
}
/* new StructureBoundingBox(int[]): six values, anything else leaves the box at 0 */
static SBB io_bb_from(const Nbt *t) {
    if (!t || t->type != TAG_INT_ARRAY || t->count != 6) return sbb(0, 0, 0, 0, 0, 0);
    return sbb(t->ints[0], t->ints[1], t->ints[2], t->ints[3], t->ints[4], t->ints[5]);
}
static int io_is_num(const Nbt *t) { return t && t->type >= TAG_BYTE && t->type <= TAG_DOUBLE; }
/* NBTTagCompound.getInteger: any NBTPrimitive (floats floor), else 0 */
static int io_get_int(const Nbt *c, const char *k) {
    const Nbt *t = nbt_get(c, k);
    if (!io_is_num(t)) return 0;
    if (t->type == TAG_FLOAT || t->type == TAG_DOUBLE) return (int)floor(t->v.d);
    return (int32_t)(uint32_t)(uint64_t)t->v.i;
}
/* getByte (getBoolean is getByte != 0) */
static int io_get_byte(const Nbt *c, const char *k) {
    const Nbt *t = nbt_get(c, k);
    if (!io_is_num(t)) return 0;
    if (t->type == TAG_FLOAT || t->type == TAG_DOUBLE) return (int8_t)(int32_t)floor(t->v.d);
    return (int8_t)(uint8_t)(uint64_t)t->v.i;
}
static int io_get_bool(const Nbt *c, const char *k) { return io_get_byte(c, k) != 0; }
static const char *io_get_str(const Nbt *c, const char *k) { return nbt_string(c, k, ""); }
/* getTagList(key, type): the list when its element type matches, else empty */
static const Nbt *io_get_list(const Nbt *c, const char *k, TagType type) {
    const Nbt *t = nbt_get(c, k);
    if (!t || t->type != TAG_LIST || t->count == 0 || t->list_type != type) return NULL;
    return t;
}

/* ================================================================== MapGenStructureIO registry */
static const struct { int kind; const char *id; } PIECE_IDS[] = {
    /* StructureMineshaftPieces.registerStructurePieces */
    {PK_MS_CORRIDOR, "MSCorridor"}, {PK_MS_CROSS, "MSCrossing"}, {PK_MS_ROOM, "MSRoom"}, {PK_MS_STAIRS, "MSStairs"},
    /* StructureVillagePieces.registerVillagePieces (Well is only ever the Start's superclass) */
    {PK_VIL_HOUSE1, "ViBH"}, {PK_VIL_FIELD1, "ViDF"}, {PK_VIL_FIELD2, "ViF"}, {PK_VIL_TORCH, "ViL"}, {PK_VIL_HALL, "ViPH"},
    {PK_VIL_HOUSE4, "ViSH"}, {PK_VIL_WOODHUT, "ViSmH"}, {PK_VIL_CHURCH, "ViST"}, {PK_VIL_HOUSE2, "ViS"},
    {PK_VIL_START, "ViStart"}, {PK_VIL_PATH, "ViSR"}, {PK_VIL_HOUSE3, "ViTRH"}, {PK_VIL_START, "ViW"},
    /* StructureNetherBridgePieces.registerNetherFortressPieces */
    {PK_NB_CROSSING3, "NeBCr"}, {PK_NB_END, "NeBEF"}, {PK_NB_STRAIGHT, "NeBS"}, {PK_NB_CORRIDOR3, "NeCCS"},
    {PK_NB_CORRIDOR4, "NeCTB"}, {PK_NB_ENTRANCE, "NeCE"}, {PK_NB_CROSSING2, "NeSCSC"}, {PK_NB_CORRIDOR, "NeSCLT"},
    {PK_NB_CORRIDOR5, "NeSC"}, {PK_NB_CORRIDOR2, "NeSCRT"}, {PK_NB_STALK_ROOM, "NeCSR"}, {PK_NB_THRONE, "NeMT"},
    {PK_NB_CROSSING, "NeRC"}, {PK_NB_STAIRS, "NeSR"}, {PK_NB_START, "NeStart"},
    /* StructureStrongholdPieces.registerStrongholdPieces */
    {PK_SH_CHEST_CORRIDOR, "SHCC"}, {PK_SH_CORRIDOR, "SHFC"}, {PK_SH_CROSSING, "SH5C"}, {PK_SH_LEFT_TURN, "SHLT"},
    {PK_SH_LIBRARY, "SHLi"}, {PK_SH_PORTAL_ROOM, "SHPR"}, {PK_SH_PRISON, "SHPH"}, {PK_SH_RIGHT_TURN, "SHRT"},
    {PK_SH_ROOM_CROSSING, "SHRC"}, {PK_SH_STAIRS, "SHSD"}, {PK_SH_STAIRS2, "SHStart"}, {PK_SH_STRAIGHT, "SHS"},
    {PK_SH_STAIRS_STRAIGHT, "SHSSD"},
    /* ComponentScatteredFeaturePieces.registerScatteredFeaturePieces */
    {PK_TP_DESERT, "TeDP"}, {PK_TP_JUNGLE, "TeJP"}, {PK_TP_SWAMP, "TeSH"}, {PK_TP_IGLOO, "Iglu"},
    /* StructureOceanMonumentPieces.registerOceanMonumentPieces (WingRoom is not registered; only the MonumentBuilding
     * is ever a component of the start) */
    {PK_MON_BUILDING, "OMB"}, {PK_MON_CORE, "OMCR"}, {PK_MON_DX, "OMDXR"}, {PK_MON_DXY, "OMDXYR"}, {PK_MON_DY, "OMDYR"},
    {PK_MON_DYZ, "OMDYZR"}, {PK_MON_DZ, "OMDZR"}, {PK_MON_ENTRY, "OMEntry"}, {PK_MON_PENTHOUSE, "OMPenthouse"},
    {PK_MON_SIMPLE, "OMSimple"}, {PK_MON_SIMPLE_TOP, "OMSimpleT"},
    /* StructureEndCityPieces.registerPieces, WoodlandMansionPieces.registerWoodlandMansionPieces */
    {PK_EC_TEMPLATE, "ECP"}, {PK_WM_TEMPLATE, "WMP"},
};
static const char *const START_IDS[ST_COUNT] = {
    [ST_MINESHAFT] = "Mineshaft", [ST_VILLAGE] = "Village", [ST_STRONGHOLD] = "Stronghold", [ST_TEMPLE] = "Temple",
    [ST_MONUMENT] = "Monument", [ST_MANSION] = "Mansion", [ST_FORTRESS] = "Fortress", [ST_ENDCITY] = "EndCity"};
/* MapGenStructure.getStructureName is the same string as the start's registry name for every generator */
#define STRUCTURE_NAME(type) START_IDS[type]

static const char *piece_id(int kind) {
    for (size_t i = 0; i < sizeof PIECE_IDS / sizeof PIECE_IDS[0]; i++)
        if (PIECE_IDS[i].kind == kind) return PIECE_IDS[i].id;
    return NULL;
}
static int piece_kind_by_id(const char *id) {
    for (size_t i = 0; i < sizeof PIECE_IDS / sizeof PIECE_IDS[0]; i++)
        if (!strcmp(PIECE_IDS[i].id, id)) return PIECE_IDS[i].kind;
    return -1;
}
static int start_type_by_id(const char *id) {
    for (int i = 0; i < ST_COUNT; i++)
        if (!strcmp(START_IDS[i], id)) return i;
    return -1;
}

static const char *const ROTATION_NAMES[4] = {"NONE", "CLOCKWISE_90", "CLOCKWISE_180", "COUNTERCLOCKWISE_90"};
static const char *const MIRROR_NAMES[3] = {"NONE", "LEFT_RIGHT", "FRONT_BACK"};
static const char *const SH_DOOR_NAMES[4] = {"OPENING", "WOOD_DOOR", "GRATES", "IRON_DOOR"};
/* Enum.valueOf (an unknown name throws in vanilla; the first constant is used here) */
static int enum_value_of(const char *const *names, int n, const char *s) {
    for (int i = 0; i < n; i++)
        if (!strcmp(names[i], s)) return i;
    return 0;
}

/* ================================================================== pieces: writeStructureToNBT */
static void piece_write_fields(const Piece *p, Nbt *t) {
    switch (p->kind) {
    /* StructureMineshaftPieces.Peice: MST, then the subclass */
    case PK_MS_ROOM: {
        io_int(t, "MST", MS_TYPE(p));
        Nbt *l = nbt_new(TAG_LIST, "Entrances");
        l->list_type = TAG_INT_ARRAY;
        for (int i = 0; i < p->nboxes; i++) io_append(l, io_bb_tag(NULL, &p->boxes[i]));
        io_append(t, l);
        break;
    }
    case PK_MS_CORRIDOR:
        io_int(t, "MST", MS_TYPE(p));
        io_bool(t, "hr", p->v[1]);
        io_bool(t, "sc", p->v[2]);
        io_bool(t, "hps", p->v[3]);
        io_int(t, "Num", p->v[4]);
        break;
    case PK_MS_CROSS:
        io_int(t, "MST", MS_TYPE(p));
        io_bool(t, "tf", p->v[2]);
        io_int(t, "D", fac_hindex(p->v[1]));
        break;
    case PK_MS_STAIRS:
        io_int(t, "MST", MS_TYPE(p));
        break;
    /* ComponentScatteredFeaturePieces.Feature: Width, Height, Depth, HPos, then the subclass */
    case PK_TP_DESERT: case PK_TP_JUNGLE: case PK_TP_SWAMP: case PK_TP_IGLOO:
        io_int(t, "Width", TP_WIDTH(p));
        io_int(t, "Height", TP_HEIGHT(p));
        io_int(t, "Depth", TP_DEPTH(p));
        io_int(t, "HPos", TP_HPOS(p));
        if (p->kind == PK_TP_DESERT) {
            io_bool(t, "hasPlacedChest0", p->v[4]);
            io_bool(t, "hasPlacedChest1", p->v[5]);
            io_bool(t, "hasPlacedChest2", p->v[6]);
            io_bool(t, "hasPlacedChest3", p->v[7]);
        } else if (p->kind == PK_TP_JUNGLE) {
            io_bool(t, "placedMainChest", p->v[4]);
            io_bool(t, "placedHiddenChest", p->v[5]);
            io_bool(t, "placedTrap1", p->v[6]);
            io_bool(t, "placedTrap2", p->v[7]);
        } else if (p->kind == PK_TP_SWAMP) {
            io_bool(t, "Witch", p->v[4]);
        }
        break;
    /* StructureVillagePieces.Village: HPos, VCount, Type (byte), Zombie, then the subclass */
    case PK_VIL_START: case PK_VIL_PATH: case PK_VIL_TORCH: case PK_VIL_HOUSE4: case PK_VIL_CHURCH: case PK_VIL_HOUSE1:
    case PK_VIL_WOODHUT: case PK_VIL_HALL: case PK_VIL_FIELD1: case PK_VIL_FIELD2: case PK_VIL_HOUSE2: case PK_VIL_HOUSE3:
        io_int(t, "HPos", VIL_GROUND(p));
        io_int(t, "VCount", VIL_VCOUNT(p));
        io_byte(t, "Type", VIL_TYPE(p));
        io_bool(t, "Zombie", VIL_ZOMBIE(p));
        switch (p->kind) {
        case PK_VIL_FIELD1:
            io_int(t, "CA", VIL_CROP(p, 0));
            io_int(t, "CB", VIL_CROP(p, 1));
            io_int(t, "CC", VIL_CROP(p, 2));
            io_int(t, "CD", VIL_CROP(p, 3));
            break;
        case PK_VIL_FIELD2:
            io_int(t, "CA", VIL_CROP(p, 0));
            io_int(t, "CB", VIL_CROP(p, 1));
            break;
        case PK_VIL_HOUSE2: io_bool(t, "Chest", VIL_CHEST(p)); break;
        case PK_VIL_WOODHUT:
            io_int(t, "T", VIL_TABLE(p));
            io_bool(t, "C", VIL_TALL(p));
            break;
        case PK_VIL_HOUSE4: io_bool(t, "Terrace", VIL_TERRACE(p)); break;
        case PK_VIL_PATH: io_int(t, "Length", VIL_LENGTH(p)); break;
        default: break;
        }
        break;
    /* StructureStrongholdPieces.Stronghold: EntryDoor, then the subclass */
    case PK_SH_STAIRS2: case PK_SH_STAIRS: case PK_SH_STRAIGHT: case PK_SH_PRISON: case PK_SH_LEFT_TURN: case PK_SH_RIGHT_TURN:
    case PK_SH_ROOM_CROSSING: case PK_SH_STAIRS_STRAIGHT: case PK_SH_CROSSING: case PK_SH_CHEST_CORRIDOR: case PK_SH_LIBRARY:
    case PK_SH_PORTAL_ROOM: case PK_SH_CORRIDOR:
        io_str(t, "EntryDoor", SH_DOOR_NAMES[SH_DOOR(p) & 3]);
        switch (p->kind) {
        case PK_SH_PORTAL_ROOM: io_bool(t, "Mob", SH_DONE(p)); break;
        case PK_SH_CROSSING:
            io_bool(t, "leftLow", SH_B1(p));
            io_bool(t, "leftHigh", SH_B2(p));
            io_bool(t, "rightLow", SH_B3(p));
            io_bool(t, "rightHigh", SH_B4(p));
            break;
        case PK_SH_LIBRARY: io_bool(t, "Tall", SH_B1(p)); break;
        case PK_SH_ROOM_CROSSING: io_int(t, "Type", SH_ROOM_TYPE(p)); break;
        case PK_SH_CHEST_CORRIDOR: io_bool(t, "Chest", SH_DONE(p)); break;
        case PK_SH_STRAIGHT:
            io_bool(t, "Left", SH_B1(p));
            io_bool(t, "Right", SH_B2(p));
            break;
        case PK_SH_STAIRS: case PK_SH_STAIRS2: io_bool(t, "Source", SH_SOURCE(p)); break;
        case PK_SH_CORRIDOR: io_int(t, "Steps", SH_STEPS(p)); break;
        default: break;
        }
        break;
    /* StructureNetherBridgePieces: Corridor / Corridor2 Chest, Throne Mob, End Seed */
    case PK_NB_CORRIDOR: case PK_NB_CORRIDOR2: io_bool(t, "Chest", p->v[0]); break;
    case PK_NB_THRONE: io_bool(t, "Mob", p->v[0]); break;
    case PK_NB_END: io_int(t, "Seed", p->v[0]); break;
    /* StructureComponentTemplate: TPX/TPY/TPZ, then CityTemplate (Template, Rot, OW) / MansionTemplate (Template, Rot,
     * Mi) */
    case PK_EC_TEMPLATE:
        io_int(t, "TPX", (int)p->tpl_x);
        io_int(t, "TPY", (int)p->tpl_y);
        io_int(t, "TPZ", (int)p->tpl_z);
        io_str(t, "Template", EC_NAME(p) >= 0 && EC_NAME(p) < EC_NAME_COUNT ? EC_NAMES[EC_NAME(p)] + 8 : "");
        io_str(t, "Rot", ROTATION_NAMES[EC_ROT(p) & 3]);
        io_bool(t, "OW", EC_OW(p));
        break;
    case PK_WM_TEMPLATE:
        io_int(t, "TPX", (int)p->tpl_x);
        io_int(t, "TPY", (int)p->tpl_y);
        io_int(t, "TPZ", (int)p->tpl_z);
        io_str(t, "Template", p->extra ? (const char *)p->extra : "");
        io_str(t, "Rot", ROTATION_NAMES[p->v[0] & 3]);
        io_str(t, "Mi", MIRROR_NAMES[p->v[1] >= 0 && p->v[1] <= 2 ? p->v[1] : 0]);
        break;
    default:
        break;                      /* monument pieces, the other fortress pieces: nothing of their own */
    }
}

/* StructureComponent.createStructureBaseNBT: id, BB, O, GD, writeStructureToNBT */
static Nbt *piece_write_nbt(const Piece *p) {
    const char *id = piece_id(p->kind);
    if (!id) return NULL;
    Nbt *t = nbt_new(TAG_COMPOUND, NULL);
    io_str(t, "id", id);
    io_append(t, io_bb_tag("BB", &p->bb));
    io_int(t, "O", p->facing == F_NONE ? -1 : fac_hindex(p->facing));
    io_int(t, "GD", p->depth);
    piece_write_fields(p, t);
    return t;
}

/* ================================================================== pieces: readStructureBaseNBT */
/* Block.getBlockById + `instanceof BlockCrops` (wheat, carrots, potatoes, beetroots) */
static int vil_is_crop(int id) { return id == B_WHEAT || id == B_CARROTS || id == B_POTATOES || id == VIL_B_BEETROOTS; }

/* MapGenStructureIO.getStructureComponent. Returns NULL for an unknown id (vanilla adds a null component, which then
 * throws in generateStructure; the piece is skipped here). */
static Piece *piece_read_nbt(const Nbt *t) {
    const char *id = io_get_str(t, "id");
    int kind = piece_kind_by_id(id);
    if (kind < 0) {
        log_warn("Skipping Piece with id %s", id);
        return NULL;
    }
    Piece *p = piece_new(kind, io_get_int(t, "GD"));
    p->bb = io_bb_from(nbt_get(t, "BB"));
    int o = io_get_int(t, "O");
    piece_set_facing(p, o == -1 ? F_NONE : fac_from_hindex(abs(o % 4)));   /* EnumFacing.byHorizontalIndex */
    switch (kind) {
    case PK_MS_ROOM: {
        MS_TYPE(p) = (unsigned)io_get_int(t, "MST") < 2 ? io_get_int(t, "MST") : 0;   /* MapGenMineshaft.Type.byId */
        const Nbt *l = io_get_list(t, "Entrances", TAG_INT_ARRAY);
        for (int i = 0; l && i < l->count; i++) piece_add_box(p, io_bb_from(l->children[i]));
        break;
    }
    case PK_MS_CORRIDOR:
        MS_TYPE(p) = (unsigned)io_get_int(t, "MST") < 2 ? io_get_int(t, "MST") : 0;
        p->v[1] = io_get_bool(t, "hr");
        p->v[2] = io_get_bool(t, "sc");
        p->v[3] = io_get_bool(t, "hps");
        p->v[4] = io_get_int(t, "Num");
        break;
    case PK_MS_CROSS:
        MS_TYPE(p) = (unsigned)io_get_int(t, "MST") < 2 ? io_get_int(t, "MST") : 0;
        p->v[2] = io_get_bool(t, "tf");
        p->v[1] = fac_from_hindex(abs(io_get_int(t, "D") % 4));
        break;
    case PK_MS_STAIRS:
        MS_TYPE(p) = (unsigned)io_get_int(t, "MST") < 2 ? io_get_int(t, "MST") : 0;
        break;
    case PK_TP_DESERT: case PK_TP_JUNGLE: case PK_TP_SWAMP: case PK_TP_IGLOO:
        TP_WIDTH(p) = io_get_int(t, "Width");
        TP_HEIGHT(p) = io_get_int(t, "Height");
        TP_DEPTH(p) = io_get_int(t, "Depth");
        TP_HPOS(p) = io_get_int(t, "HPos");
        if (kind == PK_TP_DESERT) {
            p->v[4] = io_get_bool(t, "hasPlacedChest0");
            p->v[5] = io_get_bool(t, "hasPlacedChest1");
            p->v[6] = io_get_bool(t, "hasPlacedChest2");
            p->v[7] = io_get_bool(t, "hasPlacedChest3");
        } else if (kind == PK_TP_JUNGLE) {
            p->v[4] = io_get_bool(t, "placedMainChest");
            p->v[5] = io_get_bool(t, "placedHiddenChest");
            p->v[6] = io_get_bool(t, "placedTrap1");
            p->v[7] = io_get_bool(t, "placedTrap2");
        } else if (kind == PK_TP_SWAMP) {
            p->v[4] = io_get_bool(t, "Witch");
        }
        break;
    case PK_VIL_START: case PK_VIL_PATH: case PK_VIL_TORCH: case PK_VIL_HOUSE4: case PK_VIL_CHURCH: case PK_VIL_HOUSE1:
    case PK_VIL_WOODHUT: case PK_VIL_HALL: case PK_VIL_FIELD1: case PK_VIL_FIELD2: case PK_VIL_HOUSE2: case PK_VIL_HOUSE3:
        VIL_GROUND(p) = io_get_int(t, "HPos");
        VIL_VCOUNT(p) = io_get_int(t, "VCount");
        VIL_TYPE(p) = io_get_byte(t, "Type");
        if (io_get_bool(t, "Desert")) VIL_TYPE(p) = 1;      /* pre-1.10 villages */
        VIL_ZOMBIE(p) = io_get_bool(t, "Zombie");
        switch (kind) {
        case PK_VIL_FIELD1: {
            static const char *const k[4] = {"CA", "CB", "CC", "CD"};
            static const int def[4] = {B_WHEAT, B_CARROTS, B_POTATOES, VIL_B_BEETROOTS};
            for (int i = 0; i < 4; i++) {
                int b = io_get_int(t, k[i]);
                VIL_CROP(p, i) = vil_is_crop(b) ? b : def[i];
            }
            break;
        }
        case PK_VIL_FIELD2:                                 /* Field2 keeps whatever block id is stored */
            VIL_CROP(p, 0) = io_get_int(t, "CA");
            VIL_CROP(p, 1) = io_get_int(t, "CB");
            break;
        case PK_VIL_HOUSE2: VIL_CHEST(p) = io_get_bool(t, "Chest"); break;
        case PK_VIL_WOODHUT:
            VIL_TABLE(p) = io_get_int(t, "T");
            VIL_TALL(p) = io_get_bool(t, "C");
            break;
        case PK_VIL_HOUSE4: VIL_TERRACE(p) = io_get_bool(t, "Terrace"); break;
        case PK_VIL_PATH: VIL_LENGTH(p) = io_get_int(t, "Length"); break;
        default: break;
        }
        break;
    case PK_SH_STAIRS2: case PK_SH_STAIRS: case PK_SH_STRAIGHT: case PK_SH_PRISON: case PK_SH_LEFT_TURN: case PK_SH_RIGHT_TURN:
    case PK_SH_ROOM_CROSSING: case PK_SH_STAIRS_STRAIGHT: case PK_SH_CROSSING: case PK_SH_CHEST_CORRIDOR: case PK_SH_LIBRARY:
    case PK_SH_PORTAL_ROOM: case PK_SH_CORRIDOR:
        SH_DOOR(p) = enum_value_of(SH_DOOR_NAMES, 4, io_get_str(t, "EntryDoor"));
        SH_LAST_PLACED(p) = -1;
        switch (kind) {
        case PK_SH_PORTAL_ROOM: SH_DONE(p) = io_get_bool(t, "Mob"); break;
        case PK_SH_CROSSING:
            SH_B1(p) = io_get_bool(t, "leftLow");
            SH_B2(p) = io_get_bool(t, "leftHigh");
            SH_B3(p) = io_get_bool(t, "rightLow");
            SH_B4(p) = io_get_bool(t, "rightHigh");
            break;
        case PK_SH_LIBRARY: SH_B1(p) = io_get_bool(t, "Tall"); break;
        case PK_SH_ROOM_CROSSING: SH_ROOM_TYPE(p) = io_get_int(t, "Type"); break;
        case PK_SH_CHEST_CORRIDOR: SH_DONE(p) = io_get_bool(t, "Chest"); break;
        case PK_SH_STRAIGHT:
            SH_B1(p) = io_get_bool(t, "Left");
            SH_B2(p) = io_get_bool(t, "Right");
            break;
        case PK_SH_STAIRS: case PK_SH_STAIRS2: SH_SOURCE(p) = io_get_bool(t, "Source"); break;
        case PK_SH_CORRIDOR: SH_STEPS(p) = io_get_int(t, "Steps"); break;
        default: break;
        }
        break;
    case PK_NB_CORRIDOR: case PK_NB_CORRIDOR2: p->v[0] = io_get_bool(t, "Chest"); break;
    case PK_NB_THRONE: p->v[0] = io_get_bool(t, "Mob"); break;
    case PK_NB_END: p->v[0] = io_get_int(t, "Seed"); break;
    case PK_EC_TEMPLATE: {
        /* CityTemplate.readStructureFromNBT -> loadTemplate -> setup: the box comes from the template again */
        char path[160];
        snprintf(path, sizeof path, "endcity/%s", io_get_str(t, "Template"));
        int name = -1;
        for (int i = 0; i < EC_NAME_COUNT; i++)
            if (!strcmp(EC_NAMES[i], path)) name = i;
        if (name < 0) {
            log_warn("Skipping end city piece with template %s", path);
            piece_free(p);
            return NULL;
        }
        int depth = p->depth;
        piece_free(p);
        p = ec_template_new(name, io_get_int(t, "TPX"), io_get_int(t, "TPY"), io_get_int(t, "TPZ"),
                            enum_value_of(ROTATION_NAMES, 4, io_get_str(t, "Rot")), io_get_bool(t, "OW"));
        p->depth = depth;
        break;
    }
    case PK_WM_TEMPLATE: {
        /* MansionTemplate.readStructureFromNBT -> loadTemplate -> setup */
        int depth = p->depth;
        piece_free(p);
        PieceList tmp = {0};
        WmPos pos = {io_get_int(t, "TPX"), io_get_int(t, "TPY"), io_get_int(t, "TPZ")};
        wm_add_template(&tmp, io_get_str(t, "Template"), pos, enum_value_of(ROTATION_NAMES, 4, io_get_str(t, "Rot")),
                        enum_value_of(MIRROR_NAMES, 3, io_get_str(t, "Mi")));
        p = tmp.items[0];
        plist_free(&tmp, 0);
        p->depth = depth;
        break;
    }
    default:
        break;
    }
    return p;
}

/* ================================================================== starts */
/* ChunkPos.hashCode */
static int32_t chunkpos_hash(int x, int z) {
    uint32_t a = 1664525u * (uint32_t)x + 1013904223u;
    uint32_t b = 1664525u * ((uint32_t)z ^ 0xDEADBEEFu) + 1013904223u;
    return (int32_t)(a ^ b);
}

/* StructureStart.writeStructureComponentsToNBT(cx, cz): id, ChunkX, ChunkZ, BB, Children, then writeToNBT
 * (MapGenVillage.Start "Valid", StartMonument "Processed"). Compound keys are in insertion order (see
 * nbt_java_order). */
static Nbt *start_write_nbt(const Start *s, int cx, int cz, const char *name) {
    Nbt *t = nbt_new(TAG_COMPOUND, name);
    io_str(t, "id", START_IDS[s->type]);
    io_int(t, "ChunkX", cx);
    io_int(t, "ChunkZ", cz);
    io_append(t, io_bb_tag("BB", &s->bb));
    Nbt *ch = nbt_new(TAG_LIST, "Children");
    ch->list_type = TAG_COMPOUND;
    for (int i = 0; i < s->pieces.count; i++) {
        Nbt *pt = piece_write_nbt(s->pieces.items[i]);
        if (pt) io_append(ch, pt);
    }
    io_append(t, ch);
    if (s->type == ST_VILLAGE) io_bool(t, "Valid", s->sizeable);
    if (s->type == ST_MONUMENT) {
        /* processed is a HashSet<ChunkPos>: HashMap order of ChunkPos.hashCode over the insertion order */
        Nbt *l = nbt_new(TAG_LIST, "Processed");
        l->list_type = TAG_COMPOUND;
        if (s->nprocessed > 0) {
            int32_t *h = xmalloc(sizeof(int32_t) * (size_t)s->nprocessed);
            int *perm = xmalloc(sizeof(int) * (size_t)s->nprocessed);
            for (int i = 0; i < s->nprocessed; i++)
                h[i] = chunkpos_hash((int32_t)(uint32_t)s->processed[i], (int32_t)(s->processed[i] >> 32));
            jhm_order(h, s->nprocessed, perm);
            for (int i = 0; i < s->nprocessed; i++) {
                int64_t k = s->processed[perm[i]];
                Nbt *c = nbt_new(TAG_COMPOUND, NULL);
                io_int(c, "X", (int32_t)(uint32_t)k);
                io_int(c, "Z", (int32_t)(k >> 32));
                io_append(l, c);
            }
            free(perm);
            free(h);
        }
        io_append(t, l);
    }
    return t;
}

/* MapGenStructureIO.getStructureStart + readStructureComponentsFromNBT + readFromNBT. isSizeableStructure after a
 * load: MapGenVillage.Start reads "Valid"; MapGenEndCity.Start.isSizeable and WoodlandMansion.Start.isValid are not
 * saved, so reloaded end cities and mansions are no longer generated (as in vanilla); StartMonument.wasCreated is not
 * saved either, so the next generateStructure rebuilds the monument from its seed. */
static Start *start_read_nbt(const Nbt *t) {
    const char *id = io_get_str(t, "id");
    int type = start_type_by_id(id);
    if (type < 0) {
        log_warn("Skipping Structure with id %s", id);
        return NULL;
    }
    Start *s = start_new(type, io_get_int(t, "ChunkX"), io_get_int(t, "ChunkZ"));
    const Nbt *ch = io_get_list(t, "Children", TAG_COMPOUND);
    for (int i = 0; ch && i < ch->count; i++) {
        Piece *p = piece_read_nbt(ch->children[i]);
        if (p) plist_add(&s->pieces, p);
    }
    if (nbt_get(t, "BB")) s->bb = io_bb_from(nbt_get(t, "BB"));
    else start_update_bb(s);        /* vanilla leaves the box null (and fails later) */
    switch (type) {
    case ST_VILLAGE: s->sizeable = io_get_bool(t, "Valid"); break;
    case ST_ENDCITY: case ST_MANSION: s->sizeable = 0; break;
    case ST_MONUMENT: {
        s->created = 0;
        const Nbt *l = nbt_get(t, "Processed");
        if (l && l->type == TAG_LIST && l->count > 0 && l->list_type == TAG_COMPOUND) {
            for (int i = 0; i < l->count; i++) {
                int64_t k = chunk_key(io_get_int(l->children[i], "X"), io_get_int(l->children[i], "Z"));
                int dup = 0;
                for (int j = 0; j < s->nprocessed; j++) if (s->processed[j] == k) dup = 1;   /* a Set */
                if (dup) continue;
                if (s->nprocessed == s->capprocessed) {
                    s->capprocessed = s->capprocessed ? s->capprocessed * 2 : 16;
                    s->processed = xrealloc(s->processed, sizeof(int64_t) * (size_t)s->capprocessed);
                }
                s->processed[s->nprocessed++] = k;
            }
        }
        break;
    }
    default: break;
    }
    return s;
}

/* ================================================================== MapGenStructureData */
typedef struct {
    char key[32];                   /* "[x,z]" (MapGenStructureData.formatChunkCoords) */
    int cx, cz, canon;              /* canon: key is exactly formatChunkCoords(cx, cz) */
    Start *start;                   /* set by setStructureStart: serialised when the file is written */
    Nbt *raw;                       /* otherwise the tag read from the file */
} SdEntry;

struct SData {                      /* typedef in gen_structures.c (MapGenS.sdata) */
    int dirty;                     /* WorldSavedData.isDirty */
    SdEntry *e;                     /* the Features compound, in HashMap insertion order */
    int n, cap;
    int *slot, nslot;               /* (cx, cz) -> entry index for canonical keys (open addressing, -1 empty) */
    int loaded;                     /* starts put into the structure map by initializeStructureData */
};

static uint32_t sd_hash(int cx, int cz) { return (uint32_t)cx * 0x9E3779B1u ^ (uint32_t)cz * 0x85EBCA77u; }
static void sd_index(SData *d, int i) {
    uint32_t k = sd_hash(d->e[i].cx, d->e[i].cz) & (uint32_t)(d->nslot - 1);
    while (d->slot[k] >= 0) k = (k + 1) & (uint32_t)(d->nslot - 1);
    d->slot[k] = i;
}
static void sd_rehash(SData *d) {
    free(d->slot);
    d->nslot = 64;
    while (d->nslot < d->n * 2 + 2) d->nslot <<= 1;
    d->slot = xmalloc(sizeof(int) * (size_t)d->nslot);
    for (int i = 0; i < d->nslot; i++) d->slot[i] = -1;
    for (int i = 0; i < d->n; i++)
        if (d->e[i].canon) sd_index(d, i);
}
static int sd_find(const SData *d, int cx, int cz) {
    if (!d->nslot) return -1;
    uint32_t k = sd_hash(cx, cz) & (uint32_t)(d->nslot - 1);
    while (d->slot[k] >= 0) {
        const SdEntry *e = &d->e[d->slot[k]];
        if (e->cx == cx && e->cz == cz) return d->slot[k];
        k = (k + 1) & (uint32_t)(d->nslot - 1);
    }
    return -1;
}
static SdEntry *sd_append(SData *d, const char *key) {
    if (d->n == d->cap) {
        d->cap = d->cap ? d->cap * 2 : 64;
        d->e = xrealloc(d->e, sizeof(SdEntry) * (size_t)d->cap);
    }
    SdEntry *e = &d->e[d->n++];
    memset(e, 0, sizeof *e);
    snprintf(e->key, sizeof e->key, "%s", key);
    int x, z;
    char chk[32];
    if (sscanf(key, "[%d,%d]", &x, &z) == 2) {
        snprintf(chk, sizeof chk, "[%d,%d]", x, z);
        if (!strcmp(chk, key)) { e->cx = x; e->cz = z; e->canon = 1; }
    }
    if (e->canon) {
        if (d->n * 2 + 2 > d->nslot) sd_rehash(d);
        else sd_index(d, d->n - 1);
    }
    return e;
}

static void sd_path(const W *w, int type, char *out, size_t n) { snprintf(out, n, "%s/data/%s.dat", w->dir, STRUCTURE_NAME(type)); }

/* Long2ObjectOpenHashMap.get */
static Start *lmap_get(const LongMap *m, int64_t k) {
    if (k == 0) return m->has_null ? m->null_val : NULL;
    int pos = (int)(fu_mix(k) & m->mask);
    while (m->key[pos] != 0) {
        if (m->key[pos] == k) return m->val[pos];
        pos = (pos + 1) & m->mask;
    }
    return NULL;
}

/* MapGenStructure.initializeStructureData: World.loadData (MapStorage.getOrLoadData reads <world>/data/<name>.dat
 * gzipped, root.data -> readFromNBT -> Features), then every compound with ChunkX and ChunkZ becomes a start in the
 * structure map, visited in the Features HashMap's key order. A missing file gives empty data; an unreadable one too
 * (vanilla prints the exception and keeps the empty instance). Nothing is written here. */
static void sd_init(SCtx *c) {
    MapGenS *m = c->m;
    if (m->sdata || !c->w) return;
    SData *d = m->sdata = xcalloc(1, sizeof *d);
    W *w = c->w;
    if (!w->dir[0]) return;
    char path[1200];
    sd_path(w, m->type, path, sizeof path);
    if (!file_exists(path)) return;
    Nbt *root = nbt_load_gzip(path);
    if (!root) {
        log_warn("could not read %s", path);
        return;
    }
    Nbt *data = nbt_get(root, "data");
    Nbt *features = data && data->type == TAG_COMPOUND ? nbt_get(data, "Features") : NULL;
    if (features && features->type == TAG_COMPOUND) {
        for (int i = 0; i < features->count; i++) {
            Nbt *ch = features->children[i];
            SdEntry *e = sd_append(d, ch->name ? ch->name : "");
            e->raw = ch;                                    /* taken over from the parsed file */
            features->children[i] = NULL;
        }
        features->count = 0;
    }
    nbt_free(root);
    if (d->n == 0) return;
    int32_t *h = xmalloc(sizeof(int32_t) * (size_t)d->n);
    int *perm = xmalloc(sizeof(int) * (size_t)d->n);
    const char **keys = xmalloc(sizeof(char *) * (size_t)d->n);
    for (int i = 0; i < d->n; i++) { h[i] = jstr_hash(d->e[i].key); keys[i] = d->e[i].key; }
    java_hashmap_order_keys(h, keys, d->n, perm);
    free(keys);
    for (int i = 0; i < d->n; i++) {
        const Nbt *t = d->e[perm[i]].raw;
        if (!t || t->type != TAG_COMPOUND || !nbt_get(t, "ChunkX") || !nbt_get(t, "ChunkZ")) continue;
        Start *s = start_read_nbt(t);
        if (!s) continue;
        int64_t key = chunk_key(io_get_int(t, "ChunkX"), io_get_int(t, "ChunkZ"));
        /* a later entry for the same chunk replaces the earlier start (Map.put); only loaded starts are in the map
         * yet, so nothing else refers to it */
        Start *old = lmap_get(&m->map, key);
        lmap_put(&m->map, key, s);
        start_free(old);
        d->loaded++;
    }
    free(perm);
    free(h);
    log_info("structures: %d %s start(s) read from %s", d->loaded, STRUCTURE_NAME(m->type), path);
}

/* MapGenStructure.setStructureStart: structureData.writeInstance(start.writeStructureComponentsToNBT(cx, cz), cx, cz)
 * and markDirty */
static void sd_set_start(MapGenS *m, Start *s) {
    SData *d = m->sdata;
    if (!d) return;
    int i = sd_find(d, s->cx, s->cz);
    SdEntry *e;
    if (i >= 0) {
        e = &d->e[i];
    } else {
        char key[32];
        snprintf(key, sizeof key, "[%d,%d]", s->cx, s->cz);
        e = sd_append(d, key);
    }
    nbt_free(e->raw);
    e->raw = NULL;
    e->start = s;
    d->dirty = 1;
}

static void sd_free(MapGenS *m) {
    SData *d = m->sdata;
    if (!d) return;
    for (int i = 0; i < d->n; i++) nbt_free(d->e[i].raw);
    free(d->e);
    free(d->slot);
    free(d);
    m->sdata = NULL;
}

/* MapGenStructureData.writeToNBT wrapped by MapStorage.saveData: {"data": {"Features": {...}}} */
static Nbt *sd_build_file(const SData *d) {
    Nbt *root = nbt_new(TAG_COMPOUND, "");
    Nbt *data = nbt_new(TAG_COMPOUND, "data");
    Nbt *features = nbt_new(TAG_COMPOUND, "Features");
    if (d->n > 0) features->children = xmalloc(sizeof(Nbt *) * (size_t)d->n);
    for (int i = 0; i < d->n; i++) {
        const SdEntry *e = &d->e[i];
        Nbt *t;
        if (e->start) {
            t = start_write_nbt(e->start, e->start->cx, e->start->cz, e->key);
        } else {
            t = gw_nbt_clone(e->raw);
            if (!t) t = nbt_new(TAG_COMPOUND, NULL);
            free(t->name);
            t->name = xstrdup(e->key);
        }
        features->children[features->count++] = t;
    }
    io_append(data, features);
    io_append(root, data);
    nbt_java_order(root);
    return root;
}

/* MapStorage.saveAllData for this generator: each dirty MapGenStructureData is written and marked clean. Worlds
 * without a directory and read-only worlds never write. */
void (*structs_file_writer)(const char *path, const Nbt *root, int via_tmp);

void structs_save_data(ChunkGenerator *g, W *w) {
    StructGen *sg = g ? g->structs : NULL;
    if (!sg || !w || !w->dir[0] || w->read_only) return;
    for (int i = 0; i < ST_COUNT; i++) {
        MapGenS *m = &sg->gens[i];
        SData *d = m->sdata;
        if (!d || !d->dirty) continue;
        char dir[1100], path[1200];
        snprintf(dir, sizeof dir, "%s/data", w->dir);
        dir_create(dir);                                   /* SaveHandler creates it with the world */
        sd_path(w, m->type, path, sizeof path);
        Nbt *root = sd_build_file(d);
        if (structs_file_writer) structs_file_writer(path, root, 0);   /* MapStorage.saveData writes the file directly */
        else if (!nbt_save_gzip(path, root)) log_warn("could not write %s", path);
        nbt_free(root);
        d->dirty = 0;
    }
}

/* ================================================================== test hooks (gen.h) */
static MapGenS *io_gen_by_name(ChunkGenerator *g, const char *name) {
    StructGen *sg = g ? g->structs : NULL;
    int type = name ? start_type_by_id(name) : -1;
    return sg && type >= 0 ? &sg->gens[type] : NULL;
}

Nbt *structs_start_nbt(ChunkGenerator *g, const char *name, int cx, int cz) {
    MapGenS *m = io_gen_by_name(g, name);
    Start *s = m ? lmap_get(&m->map, chunk_key(cx, cz)) : NULL;
    if (!s) return NULL;
    char key[32];
    snprintf(key, sizeof key, "[%d,%d]", cx, cz);
    Nbt *t = start_write_nbt(s, cx, cz, key);
    nbt_java_order(t);
    return t;
}

int structs_loaded_starts(ChunkGenerator *g, const char *name) {
    MapGenS *m = io_gen_by_name(g, name);
    return m && m->sdata ? m->sdata->loaded : 0;
}

int structs_debug_reload_starts(ChunkGenerator *g, int *mismatches) {
    StructGen *sg = g ? g->structs : NULL;
    int n = 0, bad = 0;
    for (int i = 0; sg && i < ST_COUNT; i++) {
        LongMap *lm = &sg->gens[i].map;
        for (int k = -1; k < lm->n; k++) {
            Start **slot = k < 0 ? (lm->has_null ? &lm->null_val : NULL) : (lm->key[k] ? &lm->val[k] : NULL);
            if (!slot || !*slot) continue;
            Start *s = *slot;
            Nbt *t1 = start_write_nbt(s, s->cx, s->cz, "");
            Start *s2 = start_read_nbt(t1);
            if (!s2) { bad++; nbt_free(t1); continue; }
            Nbt *t2 = start_write_nbt(s2, s2->cx, s2->cz, "");
            size_t l1 = 0, l2 = 0;
            uint8_t *b1 = nbt_serialize(t1, &l1), *b2 = nbt_serialize(t2, &l2);
            if (l1 != l2 || memcmp(b1, b2, l1)) bad++;
            free(b1);
            free(b2);
            nbt_free(t1);
            nbt_free(t2);
            s2->sizeable = s->sizeable;
            /* a MonumentBuilding read back has no child rooms (vanilla does not save them), so it can only be built
             * again through the wasCreated == false path, exactly like after a real reload */
            s2->created = s->type == ST_MONUMENT ? 0 : s->created;
            SData *d = sg->gens[i].sdata;
            for (int j = 0; d && j < d->n; j++) if (d->e[j].start == s) d->e[j].start = s2;
            start_free(s);
            *slot = s2;
            n++;
        }
    }
    if (mismatches) *mismatches = bad;
    return n;
}

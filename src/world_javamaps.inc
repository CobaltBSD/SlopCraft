/* ------------------------------------------------------------------ java.util.HashSet<Long>
 * ChunkProviderServer.droppedChunks is a HashSet<Long> (Sets.newHashSet), and ChunkProviderServer.tick unloads at most
 * 100 chunks a tick in that set's iteration order, so which of more than 100 queued chunks go this tick and which
 * wait is the order of Java's HashMap: bins by the spread hash of Long.hashCode (x ^ z of ChunkPos.asLong), a bin's
 * nodes in its next-link order. A bin of 8 that would grow in a table of at least 64 becomes a red-black tree of
 * TreeNodes, whose next-link order is not insertion order (treeify and putTreeVal move the root to the front, and
 * putTreeVal links a new node right after its parent), and chunk coordinates collide a lot (every chunk of a diagonal
 * has the same x ^ z), so the trees are the common case here. This is java.util.HashMap as Java 8's later updates and
 * every later Java have it (8u504 is the one it was checked against, operation for operation: JDK-8186171's
 * removeTreeNode, which leaves a tree whole while an iterator removes from it), ported method for method: putVal,
 * resize and TreeNode.split, treeifyBin, treeify, untreeify, putTreeVal, removeNode, removeTreeNode,
 * balanceInsertion, balanceDeletion, the rotations and moveRootToFront. The tree is ordered by the spread hash, then
 * by Long.compareTo. */
typedef struct { int64_t key; int32_t hash; int next, prev, left, right, parent; uint8_t red, tree; } JLNode;
typedef struct JLongSet { int *tab; int cap, size, threshold; JLNode *nd; int nd_count, nd_cap, free_head; } JLongSet;

static int32_t jls_hash(int64_t key) {
    int32_t h = (int32_t)((uint64_t)key ^ ((uint64_t)key >> 32));     /* Long.hashCode */
    return (int32_t)((uint32_t)h ^ ((uint32_t)h >> 16));              /* HashMap.hash */
}

static int jls_new_node(JLongSet *s, int32_t hash, int64_t key, int next, int tree) {
    int i;
    if (s->free_head >= 0) { i = s->free_head; s->free_head = s->nd[i].next; }
    else {
        if (s->nd_count == s->nd_cap) {
            s->nd_cap = s->nd_cap ? s->nd_cap * 2 : 64;
            s->nd = xrealloc(s->nd, sizeof(JLNode) * (size_t)s->nd_cap);
        }
        i = s->nd_count++;
    }
    JLNode *n = &s->nd[i];
    n->key = key; n->hash = hash; n->next = next;
    n->prev = n->left = n->right = n->parent = -1;
    n->red = 0; n->tree = (uint8_t)tree;
    return i;
}

static void jls_free_node(JLongSet *s, int i) { s->nd[i].next = s->free_head; s->free_head = i; }

#define JN(i) (s->nd[i])

/* TreeNode.root */
static int jls_root(JLongSet *s, int r) {
    for (int p; (p = JN(r).parent) >= 0; ) r = p;
    return r;
}

/* the dir of treeify / putTreeVal: hash first, then Long.compareTo (keys are never equal here) */
static int jls_dir(JLongSet *s, int32_t h, int64_t k, int p) {
    if (JN(p).hash > h) return -1;
    if (JN(p).hash < h) return 1;
    return k < JN(p).key ? -1 : 1;
}

static int jls_rotate_left(JLongSet *s, int root, int p) {
    int r, pp, rl;
    if (p >= 0 && (r = JN(p).right) >= 0) {
        if ((rl = JN(p).right = JN(r).left) >= 0) JN(rl).parent = p;
        if ((pp = JN(r).parent = JN(p).parent) < 0) { root = r; JN(r).red = 0; }
        else if (JN(pp).left == p) JN(pp).left = r;
        else JN(pp).right = r;
        JN(r).left = p;
        JN(p).parent = r;
    }
    return root;
}

static int jls_rotate_right(JLongSet *s, int root, int p) {
    int l, pp, lr;
    if (p >= 0 && (l = JN(p).left) >= 0) {
        if ((lr = JN(p).left = JN(l).right) >= 0) JN(lr).parent = p;
        if ((pp = JN(l).parent = JN(p).parent) < 0) { root = l; JN(l).red = 0; }
        else if (JN(pp).right == p) JN(pp).right = l;
        else JN(pp).left = l;
        JN(l).right = p;
        JN(p).parent = l;
    }
    return root;
}

static int jls_balance_insertion(JLongSet *s, int root, int x) {
    JN(x).red = 1;
    for (int xp, xpp, xppl, xppr;;) {
        if ((xp = JN(x).parent) < 0) { JN(x).red = 0; return x; }
        if (!JN(xp).red || (xpp = JN(xp).parent) < 0) return root;
        if (xp == (xppl = JN(xpp).left)) {
            if ((xppr = JN(xpp).right) >= 0 && JN(xppr).red) {
                JN(xppr).red = 0; JN(xp).red = 0; JN(xpp).red = 1; x = xpp;
            } else {
                if (x == JN(xp).right) {
                    root = jls_rotate_left(s, root, x = xp);
                    xpp = (xp = JN(x).parent) < 0 ? -1 : JN(xp).parent;
                }
                if (xp >= 0) {
                    JN(xp).red = 0;
                    if (xpp >= 0) { JN(xpp).red = 1; root = jls_rotate_right(s, root, xpp); }
                }
            }
        } else {
            if (xppl >= 0 && JN(xppl).red) {
                JN(xppl).red = 0; JN(xp).red = 0; JN(xpp).red = 1; x = xpp;
            } else {
                if (x == JN(xp).left) {
                    root = jls_rotate_right(s, root, x = xp);
                    xpp = (xp = JN(x).parent) < 0 ? -1 : JN(xp).parent;
                }
                if (xp >= 0) {
                    JN(xp).red = 0;
                    if (xpp >= 0) { JN(xpp).red = 1; root = jls_rotate_left(s, root, xpp); }
                }
            }
        }
    }
}

static int jls_balance_deletion(JLongSet *s, int root, int x) {
    for (int xp, xpl, xpr;;) {
        if (x < 0 || x == root) return root;
        if ((xp = JN(x).parent) < 0) { JN(x).red = 0; return x; }
        if (JN(x).red) { JN(x).red = 0; return root; }
        if ((xpl = JN(xp).left) == x) {
            if ((xpr = JN(xp).right) >= 0 && JN(xpr).red) {
                JN(xpr).red = 0; JN(xp).red = 1;
                root = jls_rotate_left(s, root, xp);
                xpr = (xp = JN(x).parent) < 0 ? -1 : JN(xp).right;
            }
            if (xpr < 0) x = xp;
            else {
                int sl = JN(xpr).left, sr = JN(xpr).right;
                if ((sr < 0 || !JN(sr).red) && (sl < 0 || !JN(sl).red)) { JN(xpr).red = 1; x = xp; }
                else {
                    if (sr < 0 || !JN(sr).red) {
                        if (sl >= 0) JN(sl).red = 0;
                        JN(xpr).red = 1;
                        root = jls_rotate_right(s, root, xpr);
                        xpr = (xp = JN(x).parent) < 0 ? -1 : JN(xp).right;
                    }
                    if (xpr >= 0) {
                        JN(xpr).red = xp < 0 ? 0 : JN(xp).red;
                        if ((sr = JN(xpr).right) >= 0) JN(sr).red = 0;
                    }
                    if (xp >= 0) { JN(xp).red = 0; root = jls_rotate_left(s, root, xp); }
                    x = root;
                }
            }
        } else {
            if (xpl >= 0 && JN(xpl).red) {
                JN(xpl).red = 0; JN(xp).red = 1;
                root = jls_rotate_right(s, root, xp);
                xpl = (xp = JN(x).parent) < 0 ? -1 : JN(xp).left;
            }
            if (xpl < 0) x = xp;
            else {
                int sl = JN(xpl).left, sr = JN(xpl).right;
                if ((sl < 0 || !JN(sl).red) && (sr < 0 || !JN(sr).red)) { JN(xpl).red = 1; x = xp; }
                else {
                    if (sl < 0 || !JN(sl).red) {
                        if (sr >= 0) JN(sr).red = 0;
                        JN(xpl).red = 1;
                        root = jls_rotate_left(s, root, xpl);
                        xpl = (xp = JN(x).parent) < 0 ? -1 : JN(xp).left;
                    }
                    if (xpl >= 0) {
                        JN(xpl).red = xp < 0 ? 0 : JN(xp).red;
                        if ((sl = JN(xpl).left) >= 0) JN(sl).red = 0;
                    }
                    if (xp >= 0) { JN(xp).red = 0; root = jls_rotate_right(s, root, xp); }
                    x = root;
                }
            }
        }
    }
}

static void jls_move_root_to_front(JLongSet *s, int root) {
    if (root < 0 || !s->cap) return;
    int index = (s->cap - 1) & JN(root).hash;
    int first = s->tab[index];
    if (root == first) return;
    s->tab[index] = root;
    int rp = JN(root).prev, rn = JN(root).next;
    if (rn >= 0) JN(rn).prev = rp;
    if (rp >= 0) JN(rp).next = rn;
    if (first >= 0) JN(first).prev = root;
    JN(root).next = first;
    JN(root).prev = -1;
}

/* TreeNode.treeify over the bin that starts at head (already TreeNodes linked by next/prev) */
static void jls_treeify(JLongSet *s, int head) {
    int root = -1;
    for (int x = head, next; x >= 0; x = next) {
        next = JN(x).next;
        JN(x).left = JN(x).right = -1;
        if (root < 0) { JN(x).parent = -1; JN(x).red = 0; root = x; continue; }
        for (int p = root;;) {
            int dir = jls_dir(s, JN(x).hash, JN(x).key, p);
            int xp = p;
            if ((p = dir <= 0 ? JN(p).left : JN(p).right) < 0) {
                JN(x).parent = xp;
                if (dir <= 0) JN(xp).left = x; else JN(xp).right = x;
                root = jls_balance_insertion(s, root, x);
                break;
            }
        }
    }
    jls_move_root_to_front(s, root);
}

/* TreeNode.untreeify: plain nodes in the same next order (fresh ones, as Java's replacementNode makes) */
static int jls_untreeify(JLongSet *s, int head) {
    int hd = -1, tl = -1;
    for (int q = head; q >= 0; ) {
        int qn = JN(q).next;
        int p = jls_new_node(s, JN(q).hash, JN(q).key, -1, 0);
        if (tl < 0) hd = p; else JN(tl).next = p;
        tl = p;
        jls_free_node(s, q);
        q = qn;
    }
    return hd;
}

/* HashMap.resize, with TreeNode.split for the tree bins */
static void jls_resize(JLongSet *s) {
    int old_cap = s->cap, new_cap, new_thr;
    if (old_cap > 0) { new_cap = old_cap << 1; new_thr = s->threshold << 1; }   /* oldCap >= 16 always here */
    else { new_cap = 16; new_thr = 12; }
    int *old = s->tab;
    s->tab = xmalloc(sizeof(int) * (size_t)new_cap);
    for (int i = 0; i < new_cap; i++) s->tab[i] = -1;
    s->cap = new_cap;
    s->threshold = new_thr;
    for (int j = 0; j < old_cap; j++) {
        int e = old[j];
        if (e < 0) continue;
        if (JN(e).next < 0) { s->tab[JN(e).hash & (new_cap - 1)] = e; continue; }
        int lo_h = -1, lo_t = -1, hi_h = -1, hi_t = -1, lc = 0, hc = 0;
        int tree = JN(e).tree;
        for (int p = e, nx; p >= 0; p = nx) {
            nx = JN(p).next;
            JN(p).next = -1;
            if ((JN(p).hash & old_cap) == 0) {
                if (tree) JN(p).prev = lo_t;
                if (lo_t < 0) lo_h = p; else JN(lo_t).next = p;
                lo_t = p; lc++;
            } else {
                if (tree) JN(p).prev = hi_t;
                if (hi_t < 0) hi_h = p; else JN(hi_t).next = p;
                hi_t = p; hc++;
            }
        }
        if (!tree) { s->tab[j] = lo_h; s->tab[j + old_cap] = hi_h; continue; }
        /* TreeNode.split */
        if (lo_h >= 0) {
            if (lc <= 6) s->tab[j] = jls_untreeify(s, lo_h);
            else { s->tab[j] = lo_h; if (hi_h >= 0) jls_treeify(s, lo_h); }
        }
        if (hi_h >= 0) {
            if (hc <= 6) s->tab[j + old_cap] = jls_untreeify(s, hi_h);
            else { s->tab[j + old_cap] = hi_h; if (lo_h >= 0) jls_treeify(s, hi_h); }
        }
    }
    free(old);
}

/* HashMap.treeifyBin */
static void jls_treeify_bin(JLongSet *s, int32_t hash) {
    if (s->cap < 64) { jls_resize(s); return; }
    int index = (s->cap - 1) & hash;
    int e = s->tab[index];
    if (e < 0) return;
    int hd = -1, tl = -1;
    do {
        int en = JN(e).next;
        int p = jls_new_node(s, JN(e).hash, JN(e).key, -1, 1);   /* replacementTreeNode */
        if (tl < 0) hd = p; else { JN(p).prev = tl; JN(tl).next = p; }
        tl = p;
        jls_free_node(s, e);
        e = en;
    } while (e >= 0);
    s->tab[index] = hd;
    jls_treeify(s, hd);
}

/* HashSet.add (HashMap.putVal): 1 when the key was not there */
static int jls_add(JLongSet *s, int64_t key) {
    int32_t hash = jls_hash(key);
    if (!s->cap) jls_resize(s);
    int i = (s->cap - 1) & hash, p = s->tab[i];
    if (p < 0) s->tab[i] = jls_new_node(s, hash, key, -1, 0);
    else if (JN(p).key == key) return 0;
    else if (JN(p).tree) {
        /* TreeNode.putTreeVal */
        int root = JN(p).parent >= 0 ? jls_root(s, p) : p;
        for (int q = root;;) {
            if (JN(q).hash == hash && JN(q).key == key) return 0;
            int dir = jls_dir(s, hash, key, q);
            int xp = q;
            if ((q = dir <= 0 ? JN(q).left : JN(q).right) < 0) {
                int xpn = JN(xp).next;
                int x = jls_new_node(s, hash, key, xpn, 1);
                if (dir <= 0) JN(xp).left = x; else JN(xp).right = x;
                JN(xp).next = x;
                JN(x).parent = JN(x).prev = xp;
                if (xpn >= 0) JN(xpn).prev = x;
                jls_move_root_to_front(s, jls_balance_insertion(s, root, x));
                break;
            }
        }
    } else {
        for (int bin_count = 0;; bin_count++) {
            int e = JN(p).next;
            if (e < 0) {
                JN(p).next = jls_new_node(s, hash, key, -1, 0);
                if (bin_count >= 7) jls_treeify_bin(s, hash);
                break;
            }
            if (JN(e).key == key) return 0;
            p = e;
        }
    }
    if (++s->size > s->threshold) jls_resize(s);
    return 1;
}

/* TreeNode.removeTreeNode (the node is this one, the bin's index from its hash) */
static void jls_remove_tree_node(JLongSet *s, int self, int movable) {
    int index = (s->cap - 1) & JN(self).hash;
    int first = s->tab[index], root = first, rl;
    int succ = JN(self).next, pred = JN(self).prev;
    if (pred < 0) s->tab[index] = first = succ;
    else JN(pred).next = succ;
    if (succ >= 0) JN(succ).prev = pred;
    if (first < 0) { jls_free_node(s, self); return; }
    if (JN(root).parent >= 0) root = jls_root(s, root);
    if (root < 0 || (movable && (JN(root).right < 0 || (rl = JN(root).left) < 0 || JN(rl).left < 0))) {
        s->tab[index] = jls_untreeify(s, first);   /* too small */
        jls_free_node(s, self);
        return;
    }
    int p = self, pl = JN(self).left, pr = JN(self).right, replacement;
    if (pl >= 0 && pr >= 0) {
        int sn = pr, sl;
        while ((sl = JN(sn).left) >= 0) sn = sl;   /* the successor */
        uint8_t c = JN(sn).red; JN(sn).red = JN(p).red; JN(p).red = c;
        int sr = JN(sn).right;
        int pp = JN(p).parent;
        if (sn == pr) { JN(p).parent = sn; JN(sn).right = p; }
        else {
            int sp = JN(sn).parent;
            if ((JN(p).parent = sp) >= 0) {
                if (sn == JN(sp).left) JN(sp).left = p; else JN(sp).right = p;
            }
            if ((JN(sn).right = pr) >= 0) JN(pr).parent = sn;
        }
        JN(p).left = -1;
        if ((JN(p).right = sr) >= 0) JN(sr).parent = p;
        if ((JN(sn).left = pl) >= 0) JN(pl).parent = sn;
        if ((JN(sn).parent = pp) < 0) root = sn;
        else if (p == JN(pp).left) JN(pp).left = sn;
        else JN(pp).right = sn;
        replacement = sr >= 0 ? sr : p;
    } else if (pl >= 0) replacement = pl;
    else if (pr >= 0) replacement = pr;
    else replacement = p;
    if (replacement != p) {
        int pp = JN(replacement).parent = JN(p).parent;
        if (pp < 0) { root = replacement; JN(replacement).red = 0; }
        else if (p == JN(pp).left) JN(pp).left = replacement;
        else JN(pp).right = replacement;
        JN(p).left = JN(p).right = JN(p).parent = -1;
    }
    int r = JN(p).red ? root : jls_balance_deletion(s, root, replacement);
    if (replacement == p) {   /* detach */
        int pp = JN(p).parent;
        JN(p).parent = -1;
        if (pp >= 0) {
            if (p == JN(pp).left) JN(pp).left = -1;
            else if (p == JN(pp).right) JN(pp).right = -1;
        }
    }
    if (movable) jls_move_root_to_front(s, r);
    jls_free_node(s, self);
}

/* HashMap.removeNode: movable 0 is Iterator.remove's, 1 is Set.remove's. 1 when the key was there. */
static int jls_remove(JLongSet *s, int64_t key, int movable) {
    if (!s->cap) return 0;
    int32_t hash = jls_hash(key);
    int index = (s->cap - 1) & hash, p = s->tab[index], node = -1, e;
    if (p < 0) return 0;
    if (JN(p).key == key) node = p;
    else if ((e = JN(p).next) >= 0) {
        if (JN(p).tree) {
            /* getTreeNode: from the root, by hash then Long.compareTo */
            int q = JN(p).parent >= 0 ? jls_root(s, p) : p;
            while (q >= 0 && !(JN(q).hash == hash && JN(q).key == key)) q = jls_dir(s, hash, key, q) < 0 ? JN(q).left : JN(q).right;
            node = q;
        } else {
            do {
                if (JN(e).key == key) { node = e; break; }
                p = e;
            } while ((e = JN(e).next) >= 0);
        }
    }
    if (node < 0) return 0;
    if (JN(node).tree) jls_remove_tree_node(s, node, movable);
    else {
        if (node == p) s->tab[index] = JN(node).next;
        else JN(p).next = JN(node).next;
        jls_free_node(s, node);
    }
    s->size--;
    return 1;
}

static void jls_free(JLongSet *s) {
    free(s->tab);
    free(s->nd);
    memset(s, 0, sizeof *s);
    s->free_head = -1;
}

#undef JN

/* ------------------------------------------------------------------ fastutil's Long2ObjectOpenHashMap (7.1.0)
 * ChunkProviderServer.loadedChunks, whose values() order is the order queueUnloadAll and WorldServer.saveAllChunks
 * queue chunks for unloading in - and so the order they go into droppedChunks, whose trees that order shapes. Only
 * the keys' positions are kept: open addressing with linear probing on HashCommon.mix, key 0 (chunk 0,0: fastutil's
 * "null key") in its own slot n, removal by shiftKeys, growth when the size reaches maxFill and shrinking to half
 * when it falls under a quarter of it (never below 16), rehash walking the old table from the top. new
 * Long2ObjectOpenHashMap(8192) starts at 16384 slots. Iteration: the null key first, then the slots from the top. */
typedef struct FuLongMap { int64_t *key; int n, mask, size, max_fill; uint8_t has_null; } FuLongMap;

static int fu_slot(int64_t k, int mask) {
    uint64_t h = (uint64_t)k * 0x9E3779B97F4A7C15ull;    /* HashCommon.mix(long) */
    h ^= h >> 32;
    h ^= h >> 16;
    return (int)(uint32_t)h & mask;
}

static int fu_max_fill(int n) {   /* HashCommon.maxFill(n, 0.75f): min(ceil(n * f), n - 1) */
    int m = (int)ceil((double)((float)n * 0.75f));
    return m < n - 1 ? m : n - 1;
}

static int fu_array_size(int expected) {   /* HashCommon.arraySize(expected, 0.75f) */
    int64_t need = (int64_t)ceil((double)((float)expected / 0.75f)), s = 1;
    while (s < need) s <<= 1;
    return (int)(s < 2 ? 2 : s);
}

static void fu_init(FuLongMap *m, int expected) {
    m->n = fu_array_size(expected);
    m->mask = m->n - 1;
    m->max_fill = fu_max_fill(m->n);
    m->key = xcalloc((size_t)m->n + 1, sizeof(int64_t));
    m->size = 0;
    m->has_null = 0;
}

static void fu_rehash(FuLongMap *m, int new_n) {
    int mask = new_n - 1;
    int64_t *nk = xcalloc((size_t)new_n + 1, sizeof(int64_t));
    int i = m->n;
    for (int j = m->has_null ? m->size - 1 : m->size; j-- != 0;) {
        while (m->key[--i] == 0) {}
        int pos = fu_slot(m->key[i], mask);
        while (nk[pos] != 0) pos = (pos + 1) & mask;
        nk[pos] = m->key[i];
    }
    free(m->key);
    m->key = nk;
    m->n = new_n;
    m->mask = mask;
    m->max_fill = fu_max_fill(new_n);
}

static void fu_put(FuLongMap *m, int64_t k) {
    int pos;
    if (k == 0) {
        if (m->has_null) return;
        m->has_null = 1;
        pos = m->n;
    } else {
        pos = fu_slot(k, m->mask);
        while (m->key[pos] != 0) {
            if (m->key[pos] == k) return;
            pos = (pos + 1) & m->mask;
        }
    }
    m->key[pos] = k;
    if (m->size++ >= m->max_fill) fu_rehash(m, fu_array_size(m->size + 1));
}

static void fu_shift_keys(FuLongMap *m, int pos) {
    for (;;) {
        int last = pos, slot;
        int64_t curr;
        pos = (last + 1) & m->mask;
        for (;;) {
            if ((curr = m->key[pos]) == 0) { m->key[last] = 0; return; }
            slot = fu_slot(curr, m->mask);
            if (last <= pos ? last >= slot || slot > pos : last >= slot && slot > pos) break;
            pos = (pos + 1) & m->mask;
        }
        m->key[last] = curr;
    }
}

static void fu_remove(FuLongMap *m, int64_t k) {
    if (k == 0) {
        if (!m->has_null) return;
        m->has_null = 0;
    } else {
        int pos = fu_slot(k, m->mask);
        while (m->key[pos] != k) {
            if (m->key[pos] == 0) return;
            pos = (pos + 1) & m->mask;
        }
        m->size--;
        fu_shift_keys(m, pos);
        if (m->size < m->max_fill / 4 && m->n > 16) fu_rehash(m, m->n / 2);
        return;
    }
    m->size--;
    if (m->size < m->max_fill / 4 && m->n > 16) fu_rehash(m, m->n / 2);
}

/* values() order into out (m->size entries) */
static int fu_order(const FuLongMap *m, int64_t *out) {
    int k = 0;
    if (m->has_null) out[k++] = 0;
    for (int pos = m->n; --pos >= 0;) if (m->key[pos] != 0) out[k++] = m->key[pos];
    return k;
}

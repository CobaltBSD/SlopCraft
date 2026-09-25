/* test_models_entity.c - headless sanity test for the entity / tile entity model ports (src/model_entity*.c):
 * builds every registered model and compares the ModelRenderer count (boxList), ModelBox count, quad count and
 * texture size with the values counted from the Java constructors (ModelInfo table entries).
 * Build (project root, Git Bash):
 *   clang -std=c99 -O2 -Wall -Wextra -Wno-unused-parameter -Isrc tests/test_models_entity.c src/model_entity*.c \
 *         src/util.c src/mathx.c src/json.c src/nbt.c src/compress.c src/png.c src/zip.c \
 *         -Itools/deps/include -o build/test_models_entity.exe -lopengl32 -Ltools/deps/lib -lpng -lz
 * (link line may need more util sources; see the command in the report). No GL context is needed: display lists are
 * only compiled on first render. */
#include "model_entity.h"
#include <stdio.h>
#include <string.h>

/* model_entity.c only needs this from entity.c */
int entity_is_sneaking(const Entity *e) { return e && e->sneaking; }

int main(void) {
    int n = model_info_count(), fails = 0;
    printf("%-28s %6s %6s %6s %9s\n", "model", "parts", "boxes", "quads", "texture");
    for (int i = 0; i < n; i++) {
        const ModelInfo *mi = model_info_at(i);
        Model *m = model_get(mi->key);
        if (!m) { printf("%-28s FAILED to build\n", mi->key); fails++; continue; }
        int parts = m->part_count, boxes = model_box_count(m), quads = model_quad_count(m);
        int ok = parts == mi->expect_parts && boxes == mi->expect_boxes && quads == boxes * 6 &&
                 m->tex_w == mi->tex_w && m->tex_h == mi->tex_h;
        /* every quad must have a unit normal and sane UVs (vanilla uses negative offsets, e.g. ModelDragon wing.skin -56,88) */
        for (int p = 0; p < m->part_count && ok; p++) {
            const MPart *mp = m->parts[p];
            for (int q = 0; q < mp->quad_count; q++) {
                const MQuad *mq = &mp->quads[q];
                float len = mq->n[0] * mq->n[0] + mq->n[1] * mq->n[1] + mq->n[2] * mq->n[2];
                if (len < 0.98f || len > 1.02f) {
                    /* zero-size boxes (dx/dy/dz = 0, e.g. flat planes) legitimately yield degenerate side quads */
                    int flat = 0;
                    for (int k = 1; k < 4; k++)
                        if (mq->p[k][0] == mq->p[0][0] && mq->p[k][1] == mq->p[0][1] && mq->p[k][2] == mq->p[0][2]) flat = 1;
                    float ex = 0;
                    for (int k = 0; k < 4; k++) for (int c = 0; c < 3; c++) {
                        float d = mq->p[k][c] - mq->p[(k + 2) % 4][c];
                        if (d < 0) d = -d;
                        if (d > ex) ex = d;
                    }
                    if (!flat && len != 0.0f) { ok = 0; printf("  %s part %d quad %d: bad normal\n", mi->key, p, q); break; }
                    (void)ex;
                }
                for (int k = 0; k < 4; k++)
                    if (mq->uv[k][0] < -1.001f || mq->uv[k][1] < -1.001f || mq->uv[k][0] > 2.001f || mq->uv[k][1] > 2.001f) {
                        ok = 0; printf("  %s part %d quad %d: uv out of range %.3f %.3f\n", mi->key, p, q, mq->uv[k][0], mq->uv[k][1]);
                        break;
                    }
            }
        }
        printf("%-28s %3d/%-3d %3d/%-3d %6d %4dx%-4d %s\n", mi->key, parts, mi->expect_parts, boxes, mi->expect_boxes, quads,
               m->tex_w, m->tex_h, ok ? "ok" : "MISMATCH");
        if (!ok) {
            if (m->tex_w != mi->tex_w || m->tex_h != mi->tex_h) printf("  expected texture %dx%d\n", mi->tex_w, mi->tex_h);
            fails++;
        }
    }
    printf("%d models, %d failures\n", n, fails);
    return fails ? 1 : 0;
}

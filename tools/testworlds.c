/* testworlds.c - create the generated test worlds declared in tests/testworlds.h.
 *
 * tools/testworlds.sh builds and runs this; it is not meant to be run by hand. It writes only level.dat for each
 * TW_GENERATED world (the tests generate the chunks they touch on demand) and reports what is missing for each
 * TW_COPIED one, which the script copies out of the user's own saves.
 *
 * Usage: testworlds <root> [name ...]      (root = the directory holding assets/ and build/; default "..")
 */
#include "../tests/testworlds.h"
#include "../src/assets.h"
#include "../src/block.h"
#include "../src/item.h"

int main(int argc, char **argv) {
    const char *root = argc > 1 ? argv[1] : "..";
    int made = 0, kept = 0, missing = 0;
    setvbuf(stdout, NULL, _IONBF, 0);
    blocks_init();
    item_init();
    if (!assets_init(root)) { fprintf(stderr, "assets_init(%s) failed\n", root); return 1; }
    for (int i = 0; i < TESTWORLD_COUNT; i++) {
        const TestWorldDef *d = &TEST_WORLDS[i];
        char dir[1024];
        int want = argc <= 2;
        for (int a = 2; a < argc; a++) if (!strcmp(argv[a], d->name)) want = 1;
        if (!want) continue;
        testworld_dir(root, d->name, dir, sizeof dir);
        if (d->kind == TW_COPIED) {
            if (testworld_exists(root, d->name)) { printf("have    %-14s copy of \"%s\"\n", d->name, d->origin); kept++; }
            else { printf("MISSING %-14s copy of \"%s\" - tools/testworlds.sh makes it\n", d->name, d->origin); missing++; }
            continue;
        }
        if (testworld_exists(root, d->name)) { printf("have    %-14s %s seed %lld\n", d->name, d->generator, (long long)d->seed); kept++; continue; }
        if (!testworld_create(root, d->name)) { printf("FAILED  %-14s could not create %s\n", d->name, dir); missing++; continue; }
        printf("created %-14s %s seed %lld%s%s\n", d->name, d->generator, (long long)d->seed,
               d->options && d->options[0] ? " options " : "", d->options ? d->options : "");
        made++;
    }
    printf("%d created, %d already there, %d missing\n", made, kept, missing);
    return missing ? 1 : 0;
}

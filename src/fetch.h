/* fetch.h - --fetch-assets: the game files a vanilla 1.12.2 installation has, downloaded from Mojang's public servers
 * into the layout the client reads (fetch.c). */
#ifndef SC_FETCH_H
#define SC_FETCH_H

/* Downloads into root, verifying every file's SHA-1 and size against Mojang's manifests and skipping the files that
 * are already there and valid:
 *   libraries/com/mojang/minecraft/1.12.2/minecraft-1.12.2-client.jar   the client jar, then imported into
 *                                                                       resources/ as --import-jar does
 *   assets/indexes/1.12.json, assets/objects/xx/<sha1>                  the asset index and every object in it
 *   libraries/<path>                                                    with libraries set: the version's libraries
 * Returns 1 when every file is in place. Blocking, and multi-threaded inside; logs its progress. */
int fetch_game_files(const char *root, int libraries);

#endif

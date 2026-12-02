// The game's RomFS image, laid out from a folder of game files (runtime/romfs_build.c). The game reads its data through
// one raw RomFS image; runtime/services/fs.c serves that image from this layout - the header and tables in memory, each
// file's data straight from its file in the player's romfs/ folder - so no second copy of the game data is kept.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ROMFS_DATA_START 0x200u
#define ROMFS_ADDED UINT64_MAX  // (RomfsLayoutFile.game_size: a mod's file the game doesn't have)
typedef struct {
    uint64_t start, size;  // start: offset in the image
    char *path;
    uint32_t entry;        // its entry's offset in the file table
    int mod;               // the mod it comes from (romfs_layout_mods), or -1: the game's own
    uint64_t game_size;    // the game's own file's size: the one a mod's file replaces, or ROMFS_ADDED
} RomfsLayoutFile;
typedef struct {
    uint8_t header[ROMFS_DATA_START];  // the image's first bytes (the 0x50-byte header, then zeros)
    uint64_t tables_off, tables_size;  // dir hash, dir entries, file hash and file entries, one blob
    uint8_t *tables;
    RomfsLayoutFile *files;  // sorted by start; the bytes between files read as zeros
    int nfiles;
    uint64_t size;  // the whole image
} RomfsLayout;

// Lays out the RomFS image of the folder `dir`. false = failed (why: a short message).
bool romfs_layout(const char *dir, RomfsLayout *out, char *why, size_t why_size);
void romfs_layout_free(RomfsLayout *l);

// What one mod did to the image (romfs_layout_mods).
typedef struct {
    int replaced;  // the game's files it replaces
    int added;     // files the game doesn't have
    int kept;      // files of its own left out: an earlier mod already replaces them, or a folder has that name
    bool read;     // its folder could be read
} RomfsModStats;

// romfs_layout with mods laid over the game's files: each of the nmods folders (a mod's romfs/) in order. A file with
// the same path - letters compared without case, as on a PC's file system - is served from the mod, at its own size;
// a file or folder the game doesn't have is added. When two mods have the same file, the first one's is used. stats
// (nmods entries, or NULL) says what each one did.
bool romfs_layout_mods(const char *dir, const char *const *mods, int nmods, RomfsModStats *stats, RomfsLayout *out,
                       char *why, size_t why_size);

// The file that the image serves for the RomFS path rel ("Data/x/y.bin", letters as the game writes them), found
// through the image's own tables as the game finds it: a mod's when one replaces or adds it. NULL: not in it.
const RomfsLayoutFile *romfs_layout_find(const RomfsLayout *l, const char *rel);
// Its file on this PC (romfs_layout_find's path).
const char *romfs_layout_host(const RomfsLayout *l, const char *rel);

// Bytes of file data under dir (the image is about this plus its tables).
uint64_t romfs_dir_bytes(const char *dir);

// Copies the folder tree src to dst (hard links where the file system allows: no second copy of 6 GB). progress as
// above. false = failed.
bool romfs_copy_tree(const char *src, const char *dst, void (*progress)(uint64_t done, uint64_t total));

#ifdef __cplusplus
}
#endif

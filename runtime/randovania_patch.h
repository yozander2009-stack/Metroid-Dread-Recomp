/* Randovania compatibility, GPL-3.0. The verified payload comes from
   https://github.com/randovania/open-dread-rando/blob/main/tools/create_exefs_patches.py
   and its exefs_sources/debug_input.s. */
#ifndef SWR_RANDOVANIA_PATCH_H
#define SWR_RANDOVANIA_PATCH_H

#include <stddef.h>
#include <stdio.h>
#include <string.h>

#define SWR_RANDOVANIA_BUILD_ID "646761F643AFEBB379EDD5E6A5151AF2CEF93DC1"
#define SWR_RANDOVANIA_MARKER "randovania.ips"
#define SWR_RANDOVANIA_IPS_SIZE 164

/* The complete known 2.1.0 patch. Open Dread Rando writes the same bytes into every export, so the importer
   uses this copy when an export has none (Randovania's Export Game output keeps it next to Exlaunch's subsdk9,
   which is not imported). Used for comparison only, never written into .text. */
static inline const unsigned char* swr_randovania_ips(void) {
    static const unsigned char supported[SWR_RANDOVANIA_IPS_SIZE] = {
        0x49,0x50,0x53,0x33,0x32,                         /* IPS32 */
        0x00,0xDA,0x74,0x80,0x00,0x08,0x81,0x41,0x00,0x90,0x21,0xB8,0x20,0x91,
        0x01,0x1E,0x80,0x1C,0x00,0x04,0x1F,0x20,0x03,0xD5,
        0x01,0x5D,0x98,0x80,0x00,0x15,
        'H','a','s','R','a','n','d','o','m','i','z','e','r','P','a','t','c','h','e','s',0,
        0x01,0x09,0x44,0xA0,0x00,0x58,
        0xFD,0x7B,0xB8,0xA9,0xFD,0x03,0x00,0x91,0xF3,0x0B,0x00,0xF9,0xF3,0x03,0x00,0xAA,
        0x00,0x04,0x80,0x52,0xE1,0xA3,0x00,0x91,0xFF,0x2B,0x00,0xB9,0xE0,0x2F,0x00,0xB9,
        0xE0,0xC3,0x00,0x91,0x03,0x94,0x06,0x94,0xE1,0xB3,0x00,0x91,0xE0,0x63,0x01,0x91,
        0x04,0x94,0x06,0x94,0xE1,0x1F,0x40,0xF9,0xE0,0x33,0x40,0xF9,0x21,0x00,0x00,0xAA,
        0xE0,0x03,0x13,0xAA,0x83,0x38,0x00,0x94,0x20,0x00,0x80,0xD2,0xF3,0x0B,0x40,0xF9,
        0xFD,0x7B,0xC8,0xA8,0xC0,0x03,0x5F,0xD6,
        0x00,0xAE,0x9E,0x70,0x00,0x04,0x02,0x7D,0x80,0x52,
        'E','E','O','F'
    };
    return supported;
}

static inline int swr_randovania_validate_ips(const unsigned char* data, size_t size) {
    return size == SWR_RANDOVANIA_IPS_SIZE && memcmp(data, swr_randovania_ips(), size) == 0;
}

/* Seeds imported as plain RomFS mods before the importer knew Randovania's Export Game output (#77, #117) carry Open
   Dread Rando's randomizer_powerup actors but no marker, so the game said "invalid game version". Both the Play
   screen and the runtime give such a mod the marker (the known 2.1.0 patch) once. */
#define SWR_RANDOVANIA_ACTORS "actors/items/randomizer_powerup"
static inline int swr_randovania_write_marker(const char* path) {
    FILE* f = fopen(path, "wb");
    if (!f) return 0;
    int ok = fwrite(swr_randovania_ips(), 1, SWR_RANDOVANIA_IPS_SIZE, f) == SWR_RANDOVANIA_IPS_SIZE;
    if (fclose(f) != 0) ok = 0;
    if (!ok) remove(path);
    return ok;
}

/* Randovania's Export Game output (Open Dread Rando "romfs" category) keeps changed files loose and lists them in
   romfs/replacements.json. On a console, Exlaunch's subsdk9 makes the game read those paths as "rom:/<path>" instead of
   from their .pkg; the recompiled game does the same through swr_randovania_path (svc_fs.c, dread/randovania.py). */
#define SWR_RANDOVANIA_REPLACEMENTS "replacements.json"

#endif

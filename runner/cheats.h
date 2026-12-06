#ifndef GENESIS_CHEATS_H
#define GENESIS_CHEATS_H

#include <stddef.h>

/* Local change: cheats read from a text file at run time (nothing is compiled
 * in). The file is RetroArch's .cht format, so libretro-database files for
 * Genesis drop straight in:
 *
 *   cheats = 2
 *   cheat0_desc = "Infinite lives"
 *   cheat0_code = "FFB0A3:09"
 *   cheat0_enable = false
 *   cheat1_desc = "Start with max power"
 *   cheat1_code = "ABCD-EFGH+FF1234:0003"
 *   cheat1_enable = true
 *
 * One entry may hold several codes joined by + , ; or spaces. Code spellings:
 *   AAAAAA:VV     RAM ($E00000-$FFFFFF): write byte VV every frame
 *   AAAAAA:VVVV   RAM: write word VVVV every frame (word-aligned address)
 *                 ROM ($000000-$3FFFFF): replace the byte / word read there
 *   AAAAAAVVVV    the same as AAAAAA:VVVV, without the colon (Action Replay)
 *   XXXX-XXXX     Game Genie (ROM word patch; decoded as Genesis Plus GX does)
 *   AAAAAA:LOCK   RAM byte counter kept at its current value: whenever it
 *                 drops by exactly one (a lost life) the old value is put
 *                 back; any other change (new game, extra life) stands
 *
 * The game's 68K code is recompiled ahead of time, so a ROM patch that
 * changes an INSTRUCTION has no effect; ROM patches only reach data tables and
 * values the game reads at run time. RAM codes always work.
 *
 * Cheats never run during netplay, and the "Enable cheats" master switch
 * turns them all off without touching each entry's own on/off. */

/* Load cheats for this game from two files in <dir>cheats/:
 *   the database file: the first of <rom file stem>.cht, <game name>.cht and
 *     game.cht (e.g. a libretro-database file dropped in as it is);
 *   the custom file: <same name>.custom.cht, the user's own cheats, listed
 *     after the database's. A commented template is written if it is missing.
 * Returns the entry count (both files). */
int  genesis_cheats_load(const char *dir, const char *rom_path, const char *game_name);
/* Re-read the same file (after editing it with the game running). */
int  genesis_cheats_reload(void);
/* The custom file's path (always set after load) and the database file's
 * ("" when there is none). */
const char *genesis_cheats_path(void);
const char *genesis_cheats_db_path(void);
/* 1 for entries from the custom file. */
int  genesis_cheats_is_custom(int i);

int  genesis_cheats_count(void);
const char *genesis_cheats_name(int i);
/* The entry's code text and whether every code in it parsed. */
const char *genesis_cheats_code(int i);
int  genesis_cheats_valid(int i);
int  genesis_cheats_enabled(int i);
void genesis_cheats_set_enabled(int i, int on);

/* Write each entry's on/off back to its cheatN_enable line. Returns 1 on
 * success (or when nothing changed). */
int  genesis_cheats_save(void);

/* Once per frame, before the game tick. `active` = master switch on and not
 * online: applies RAM writes, and keeps ROM patches in step (applied while
 * active and enabled, original bytes restored otherwise). */
void genesis_cheats_frame(int active);

#endif

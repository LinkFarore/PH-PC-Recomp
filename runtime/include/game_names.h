/* The names a player sees for each game's port: the program and its log, the product, the GitHub
 * repository the updater asks. One runtime serves both games; the ST tree builds with -DGAME_ST.
 * Also included by runtime/win/ph.rc (the Windows version resource). */
#ifndef GAME_NAMES_H
#define GAME_NAMES_H
#ifdef GAME_ST
#define GAME_EXE       "st-native"                  /* st-native.exe, st-native.log */
#define GAME_EXE_FILE  "st-native.exe"
#define GAME_LOG_FILE  "st-native.log"
#define GAME_PRODUCT   "Spirit Tracks PC Recomp"
#define GAME_COMPANY   "Spirit Tracks PC Recomp contributors"
#define GAME_REPO      "LinkFarore/ST-PC-Recomp"
#else
#define GAME_EXE       "ph-native"
#define GAME_EXE_FILE  "ph-native.exe"
#define GAME_LOG_FILE  "ph-native.log"
#define GAME_PRODUCT   "Phantom Hourglass PC Recomp"
#define GAME_COMPANY   "Phantom Hourglass PC Recomp contributors"
#define GAME_REPO      "LinkFarore/PH-PC-Recomp"
#endif
#endif

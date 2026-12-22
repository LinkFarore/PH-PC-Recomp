/* Which release of Phantom Hourglass this program was built for. The game code (gen/) is made from the player's
 * own ROM; the runtime reads a few places in it by address, and those move between releases. Built with PH_EUR
 * (Europe, AZEP, the decomp's config/eur), PH_JP (Japan, AZEJ) or PH_KR (Korea, AZEK); else USA (AZEE).
 * (build.sh / build_win.sh with PH_REL=eur|jp|kr.)
 *
 * RGN(usa, eur, jp, kr): an address in the game's memory in each release (or a function of the game's, by name).
 * Europe's were found by the decomp's symbol names (the symbol holding the USA address, looked up in config/eur, + the
 * same offset); Japan's and Korea's, which have no decomp config, by aligning each module's functions with a config
 * dsd made from the dump and following the relocations of the code that refers to each place. All were checked against
 * the ROMs; see docs/TECHNICAL.md, "Other releases". A USA build compiles to exactly the USA constant. 0: not found in
 * that release (the code using it checks). DTCM (0x027E....) and the memory map's bounds are the same in every release. */
#ifndef PH_REGION_H
#define PH_REGION_H
#if defined(PH_EUR)
#define RGN(usa, eur, jp, kr) (eur)
#define PH_GAME_CODE "AZEP"                       /* the header's game code this program plays */
#define PH_RELEASE   "Europe"
#define PH_REL_ID    1
#elif defined(PH_JP)
#define RGN(usa, eur, jp, kr) (jp)
#define PH_GAME_CODE "AZEJ"
#define PH_RELEASE   "Japan"
#define PH_REL_ID    2
#elif defined(PH_KR)
#define RGN(usa, eur, jp, kr) (kr)
#define PH_GAME_CODE "AZEK"
#define PH_RELEASE   "Korea"
#define PH_REL_ID    3
#else
#define RGN(usa, eur, jp, kr) (usa)
#define PH_GAME_CODE "AZEE"
#define PH_RELEASE   "USA"
#define PH_REL_ID    0
#endif
#endif

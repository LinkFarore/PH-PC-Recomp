/* developer tools (runtime/src/devtools.c) */
#pragma once
typedef struct { const char *name; int course, map, entrance; } DevPlace;
extern const DevPlace k_dev_places[];
extern const int k_dev_nplaces;
void dev_goto(int i);
int dev_place_count(void);         /* the Developer page's places, per game */
const char *dev_place_name(int i);
int dev_give_items(void);   /* 0: no game running */
int dev_refill(void);
#define DEV_NITEMS 7
extern const char *const k_dev_items[DEV_NITEMS];
int dev_equip(int k);   /* 0 boomerang .. 6 hammer; 0 if not owned */

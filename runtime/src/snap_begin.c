/* Save states (state.c) copy the runtime's own memory between these markers: the
 * build links this file first, then the game and the runtime, then snap_end.c, and
 * then the parts a state must not touch (the window, the menu, settings, the
 * harness link, the worker threads, caches of files). */
char snap_data_begin[16] = {1};
char snap_bss_begin[16];

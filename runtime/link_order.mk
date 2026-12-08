# Link order for the save states (runtime/src/state.c): everything a state copies sits
# between rt_snap_begin.o and rt_snap_end.o; the parts a state must not touch (the
# window and menu, settings, the harness link, the worker threads, file caches) come
# after. Needs GOBJS and ROBJS.
STATE_OUT := update selftest interp3d texfilter texfilter_hq2 texfilter_hq3 texfilter_hq4 arena control font gl3d interp9 keybind padbind frontend_headless frontend_sdl hostmic launcher mapobj pool prof romfs settings single state texpack
STATE_OUTOBJS := $(addprefix rt_,$(addsuffix .o,$(STATE_OUT)))
LINKOBJS := rt_snap_begin.o $(GOBJS) $(filter-out $(STATE_OUTOBJS) rt_snap_begin.o rt_snap_end.o,$(ROBJS)) rt_snap_end.o $(STATE_OUTOBJS)

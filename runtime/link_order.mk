# Link order for the save states (runtime/src/state.c): everything a state copies sits
# between rt_snap_begin.o and rt_snap_end.o; the parts a state must not touch (the
# window and menu, settings, the harness link, the worker threads, file caches) come
# after. Needs GOBJS and ROBJS.
# A state is also good for a later build as long as everything up to and including state.c is unchanged (the game's
# code, the runtime's core, the copied memory's layout): the threads' stacks hold return addresses into that code
# only. So state.c comes right after the copied part, then the rest, and last the button layer (assist.c,
# assist_st.c), which changes in most builds: its memory isn't in a state (state.c calls assist_state_loaded() after
# a load), and its code only moves code after it. arena.c (the threads' stacks) sits with state.c, before the movable part. ui_begin.c / ui_end.c mark where the movable code and memory are
# (a state whose stacks point into it is good for its own build only). Text keeps this order only without GCC's
# hot / cold function sections: build.sh / build_win.sh compile the runtime with -fno-reorder-functions
# -fno-reorder-blocks-and-partition.
STATE_OUT := state arena ui_begin update selftest interp3d texfilter texfilter_hq2 texfilter_hq3 texfilter_hq4 control font gl3d interp9 keybind padbind frontend_headless frontend_sdl hostmic launcher mapobj pool prof romfs settings single texpack assist assist_st ui_end
STATE_OUTOBJS := $(addprefix rt_,$(addsuffix .o,$(STATE_OUT)))
LINKOBJS := rt_snap_begin.o $(GOBJS) $(filter-out $(STATE_OUTOBJS) rt_snap_begin.o rt_snap_end.o,$(ROBJS)) rt_snap_end.o $(STATE_OUTOBJS)

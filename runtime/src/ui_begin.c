/* Save states (state.c): the code and memory from here to ui_end.c are the parts a later build may move (the
 * button layer, the window, the menu, ...). A state whose threads' stacks point into this code is good for its own
 * build only; any other state also loads in later builds whose game code and runtime core are unchanged. The
 * build links this file right after state.c (runtime/link_order.mk). */
void state_movable_text_begin(void) {}

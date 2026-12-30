#include "tvitvi.h"

typedef struct {
    bool running;
    tvi_id info, menu, text;
} app;

enum { OPTION_HELLO, OPTION_LAYOUT, OPTION_QUIT, OPTION_AMOUNT };

static const char *OPTIONS[OPTION_AMOUNT] = {
    [OPTION_HELLO]  = "Say hello",
    [OPTION_LAYOUT] = "Layout",
    [OPTION_QUIT]   = "Quit",
};

static const char *TEXTS[OPTION_AMOUNT] = {
    [OPTION_HELLO]  = "Hello dear world!\nHow are you?",
    [OPTION_LAYOUT] = "Two frames are stacked on the left, and this large one is on the right.\n\nTry to resize the window!",
    [OPTION_QUIT]   = "Press enter to quit.",
};

static bool on_global(tvi_terminal *term, tvi_key_response key, void *data){
    (void)term;
    app *a = data;
    if (key.key == KEY_CHAR && key.other == 'q') {
        a->running = false;
        return true;
    }
    return false;
}

static void on_menu(tvi_terminal *term, tvi_frame *frame, tvi_key_response key, void *data){
    app *a = data;
    int choice = tvi_get_choice(term, frame->id);
    if (choice < 0) return;

    if (key.key == KEY_UP || key.key == KEY_DOWN) tvi_set_text(term, a->text, TEXTS[choice]);
    if (key.key == KEY_ENTER && choice == OPTION_QUIT) a->running = false;
}

int main(void){
    tvi_terminal term;
    tvi_init(&term);

    app a = { .running = true };
    a.info = tvi_create_info(&term, "Use up and down to choose, and q to quit.");
    a.menu = tvi_create_choice(&term, OPTIONS, OPTION_AMOUNT);
    a.text = tvi_create_info(&term, TEXTS[OPTION_HELLO]);
    tvi_set_listener(&term, a.menu, on_menu);
    tvi_set_global_listener(&term, on_global);
    tvi_placement_two_left_one_right(&term, a.info, a.menu, a.text);

    while (a.running) {
        tvi_run(&term, &a);
    }
    tvi_free(&term);
}

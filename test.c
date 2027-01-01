#include "tvitvi.h"
#include <time.h>

constexpr double LOADING_SECONDS = 3;

typedef struct {
    bool running;
    bool loading;       // The bar is moving right now
    bool show_bar;      // It has been started, so show it instead of the text
    double loading_start;
    tvi_id info, menu, text, bar;
} app;

enum { OPTION_HELLO, OPTION_LAYOUT, OPTION_LOADING, OPTION_QUIT, OPTION_AMOUNT };

static const char *OPTIONS[OPTION_AMOUNT] = {
    [OPTION_HELLO]  = "Say hello",
    [OPTION_LAYOUT] = "Layout",
    [OPTION_LOADING] = "Loading bar",
    [OPTION_QUIT]   = "Quit",
};

static const char *TEXTS[OPTION_AMOUNT] = {
    [OPTION_HELLO]  = "Hello dear world!\nHow are you?",
    [OPTION_LAYOUT] = "Two frames are stacked on the left, and this large one is on the right.\n\nTry to resize the window!",
    [OPTION_LOADING] = "Press enter to start loading.",
    [OPTION_QUIT]   = "Press enter to quit.",
};

static double now(void){
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec / 1e9;
}

static void show_option(tvi_terminal *term, app *a, int choice){
    bool bar = choice == OPTION_LOADING && a->show_bar;
    tvi_set_text(term, a->text, TEXTS[choice]);
    tvi_placement_two_left_one_right(term, a->info, a->menu, bar ? a->bar : a->text);
}

static void update_loading(tvi_terminal *term, app *a){
    if (!a->loading) return;
    double percent = (now() - a->loading_start) / LOADING_SECONDS * 100;
    tvi_set_progress(term, a->bar, percent);
    if (percent >= 100) a->loading = false;
}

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

    if (key.key == KEY_UP || key.key == KEY_DOWN) show_option(term, a, choice);
    if (key.key == KEY_ENTER && choice == OPTION_QUIT) a->running = false;
    if (key.key == KEY_ENTER && choice == OPTION_LOADING) {
        a->loading = true;
        a->show_bar = true;
        a->loading_start = now();
        show_option(term, a, choice);
    }
}

int main(void){
    tvi_terminal term;
    tvi_init(&term);

    app a = { .running = true };
    a.info = tvi_create_info(&term, "Use up and down to choose, and q to quit.");
    a.menu = tvi_create_choice(&term, OPTIONS, OPTION_AMOUNT);
    a.text = tvi_create_info(&term, TEXTS[OPTION_HELLO]);
    a.bar  = tvi_create_progress(&term);
    tvi_set_listener(&term, a.menu, on_menu);
    tvi_set_global_listener(&term, on_global);
    tvi_placement_two_left_one_right(&term, a.info, a.menu, a.text);

    while (a.running) {
        update_loading(&term, &a);
        tvi_run(&term, &a);
    }
    tvi_free(&term);
}

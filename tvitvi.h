#include "tvi_buffer.h"
#include <errno.h>
#include <signal.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>

#define ESC "\x1B"

constexpr char CLEAR[] = ESC "[2J";
constexpr char HIDE_CURSOR[] = ESC "[?25l";
constexpr char SHOW_CURSOR[] = ESC "[?25h";
constexpr char HOME[] = ESC "[H";
constexpr char ALT_SCREEN_ON[] = ESC "[?1049h";
constexpr char ALT_SCREEN_OFF[] = ESC "[?1049l";

static struct termios _tvi_orig_termios;
static volatile sig_atomic_t _tvi_resized = 0;

typedef enum {
  KEY_NONE,
  KEY_UP,
  KEY_DOWN,
  KEY_ENTER,
  KEY_ESC,
  KEY_CHAR
} tvi_key;

typedef enum {
  FRAME_TYPE_TEXT,
  FRAME_TYPE_CHOICE,
  FRAME_TYPE_PROGRESS_BAR,
  FRAME_TYPE_AMOUNT,
} tvi_frame_type;

typedef struct {
  int left, top, right, bottom;
} tvi_area;

typedef struct {
  tvi_key key;
  char other;
} tvi_key_response;

tvi_key_response tvi_read_key(void) {
  char c;
  if (read(STDIN_FILENO, &c, 1) != 1) {
    return (tvi_key_response){.key = KEY_NONE, .other = '\0'};
  }

  if (c == '\x1B') {
    char seq[2];
    if (read(STDIN_FILENO, &seq[0], 1) != 1 ||
        read(STDIN_FILENO, &seq[1], 1) != 1) {
      return (tvi_key_response){.key = KEY_ESC, .other = '\0'};
    }

    if (seq[0] == '[') {
      if (seq[1] == 'A')
        return (tvi_key_response){.key = KEY_UP, .other = '\0'};
      if (seq[1] == 'B')
        return (tvi_key_response){.key = KEY_DOWN, .other = '\0'};
    }
    return (tvi_key_response){.key = KEY_ESC, .other = '\0'};
  }

  if (c == '\r' || c == '\n') {
    return (tvi_key_response){.key = KEY_ENTER, .other = '\0'};
  }

  return (tvi_key_response){.key = KEY_CHAR, .other = c};
}

typedef struct tvi_terminal tvi_terminal;
typedef struct tvi_frame tvi_frame;

typedef void (*KeyListenerFunction)(tvi_terminal *, tvi_frame *,
                                    tvi_key_response key, void *data);
// Return true if the key is handled, and the focused frame should not get it
typedef bool (*GlobalListenerFunction)(tvi_terminal *, tvi_key_response key,
                                       void *data);
typedef void (*DrawingFunction)(tvi_terminal *, tvi_frame *);
typedef void (*MemClearFunction)(tvi_frame *);
typedef void (*KeyFunction)(tvi_terminal *, tvi_frame *, tvi_key_response key);

typedef unsigned int tvi_id; // 0 means no frame. IDs are never reused

struct tvi_frame {
  tvi_id id;    // 0 means this slot is free
  bool visible; // Hidden frames keep their data
  int placement_x;
  int placement_y;
  unsigned int height;
  unsigned int width;
  tvi_frame_type frame_type;
  void *frame_data;
  tvi_area area;
  KeyListenerFunction listener;
};

constexpr int TVI_FRAME_MAX = 16;
struct tvi_terminal {
  unsigned int height;
  unsigned int width;
  tvi_id next_id;
  tvi_id focused;
  bool dirty;
  GlobalListenerFunction global_listener;
  tvi_buffer writer_buffer;
  tvi_frame frames[TVI_FRAME_MAX];
};

// How much of the text belongs on this row, including the newline or space it
// ends with
size_t _tvi_line_length(char const *s, size_t left, size_t width) {
  size_t result_index = left <= width ? left : width;
  for (size_t i = 0; i <= width && i < left; i++) {
    if (s[i] == '\n')
      return i + 1;
    if (s[i] == ' ' && left > width)
      result_index = i + 1;
  }
  return result_index;
}

void _tvi_draw_frame_text(tvi_terminal *info, tvi_frame *frame) {

  if (frame->width == 0)
    return;

  const char *curr_char = frame->frame_data;
  size_t left = strlen(curr_char);

  for (unsigned int y = 0; y < frame->height && left > 0; y++) {
    size_t to_place = _tvi_line_length(curr_char, left, frame->width);
    size_t visible = to_place;
    if (curr_char[visible - 1] == '\n')
      visible--; // Don't send the newline itself
    if (visible > frame->width)
      visible = frame->width; // Or a space at the edge

    tvi_buffer_appendf(&info->writer_buffer, ESC "[%u;%uH",
                       frame->placement_y + y + 1, frame->placement_x + 1);
    tvi_buffer_append(&info->writer_buffer, curr_char, visible);
    curr_char += to_place;
    left -= to_place;
  }
}

void _tvi_free_frame_text(tvi_frame *frame) { free(frame->frame_data); };

constexpr int TVI_CHOICE_MAXIMUM = 256;
struct tvi_frame_choice_data {
  int selected;
  char *options[TVI_CHOICE_MAXIMUM];
};

static tvi_frame *_tvi_focused_frame(tvi_terminal *info);

void _tvi_draw_frame_choice(tvi_terminal *info, tvi_frame *frame) {
  struct tvi_frame_choice_data *data =
      (struct tvi_frame_choice_data *)frame->frame_data;
  int options_count = 0;
  while (options_count < TVI_CHOICE_MAXIMUM && data->options[options_count])
    options_count++;

  int max_draw = frame->height;
  bool focused = _tvi_focused_frame(info) == frame;

  // Keep the selected option in the middle, but never scroll past the top or
  // bottom
  int first = data->selected - max_draw / 2;
  if (first > options_count - max_draw)
    first = options_count - max_draw; // At the bottom
  if (first < 0)
    first = 0; // At the top, or everything fits

  // Arrows in the last column show that there is more above or below
  bool more_above = first > 0;
  bool more_below = first + max_draw < options_count;
  bool arrows = (more_above || more_below) && frame->width > 2;
  unsigned int text_width = arrows ? frame->width - 2 : frame->width;

  for (int y = 0; y < max_draw && first + y < options_count; ++y) {
    const char *option = data->options[first + y];
    bool selected = first + y == data->selected;
    size_t length = strcspn(option, "\n"); // One row per option
    if (length > text_width)
      length = text_width;

    tvi_buffer_appendf(&info->writer_buffer, ESC "[%u;%uH%s",
                       frame->placement_y + y + 1, frame->placement_x + 1,
                       !selected ? ""
                       : focused ? ESC "[7m"
                                 : ESC
                           "[4m"); // Inverted, or underlined without focus
    tvi_buffer_append(&info->writer_buffer, option, length);
    if (selected) {
      tvi_buffer_append_repeat(&info->writer_buffer, ' ',
                               text_width - length); // Highlight the whole row
      tvi_buffer_appendf(&info->writer_buffer, ESC "[27;24m");
    }

    bool up = arrows && more_above && y == 0;
    bool down = arrows && more_below && y == max_draw - 1;
    if (up || down) {
      const char *arrow = up && down ? "↕"
                          : up       ? "↑"
                                     : "↓"; // Both if there is only one row
      tvi_buffer_appendf(&info->writer_buffer, ESC "[%u;%uH%s",
                         frame->placement_y + y + 1,
                         frame->placement_x + frame->width, arrow);
    }
  }
}

void _tvi_free_frame_choice(tvi_frame *frame) {
  struct tvi_frame_choice_data *data =
      (struct tvi_frame_choice_data *)frame->frame_data;
  for (int i = 0; i < TVI_CHOICE_MAXIMUM; ++i) {
    if (data->options[i])
      free(data->options[i]);
  }
  free(data);
}

void _tvi_key_frame_choice(tvi_terminal *info, tvi_frame *frame,
                                  tvi_key_response key) {
  struct tvi_frame_choice_data *data =
      (struct tvi_frame_choice_data *)frame->frame_data;
  int next = data->selected;
  if (key.key == KEY_UP)
    next--;
  if (key.key == KEY_DOWN)
    next++;

  if (next == data->selected)
    return;
  if (next < 0 || next >= TVI_CHOICE_MAXIMUM || !data->options[next])
    return; // Already at the end
  data->selected = next;
  info->dirty = true;
}

void _tvi_draw_frame_progress(tvi_terminal *info, tvi_frame *frame) {
    constexpr int GRAPHICAL_CHARS = 7; // "[] 100%"
    static const char *PARTIAL[] = {"", "▏", "▎", "▍", "▌", "▋", "▊", "▉"};

    int to_fill = (int)frame->width - GRAPHICAL_CHARS;
    if (to_fill < 1 || frame->height == 0) return;

    float progress = *(float *)frame->frame_data;
    int eighths = progress * to_fill * 8 / 100;
    int whole_blocks = eighths / 8;
    int rest = eighths % 8;
    int empty = to_fill - whole_blocks - (rest > 0);

    tvi_buffer *out = &info->writer_buffer;
    tvi_buffer_appendf(out, ESC "[%u;%uH[", frame->placement_y + 1, frame->placement_x + 1);
    for (int i = 0; i < whole_blocks; ++i) tvi_buffer_appendf(out, "█");
    tvi_buffer_appendf(out, "%s", PARTIAL[rest]);
    tvi_buffer_append_repeat(out, ' ', empty);
    tvi_buffer_appendf(out, "] %3d%%", (int)progress);
}

void _tvi_free_frame_progress(tvi_frame *frame){
    free((float*)frame->frame_data);
}

DrawingFunction DRAWING_FUNCTIONS[FRAME_TYPE_AMOUNT] = {
    _tvi_draw_frame_text, _tvi_draw_frame_choice, _tvi_draw_frame_progress};
MemClearFunction DELETING_FUNCTIONS[FRAME_TYPE_AMOUNT] = {
    _tvi_free_frame_text, _tvi_free_frame_choice, _tvi_free_frame_progress};
KeyFunction KEY_FUNCTIONS[FRAME_TYPE_AMOUNT] = {[FRAME_TYPE_CHOICE] =
                                                    _tvi_key_frame_choice};

static void _tvi_sigwinch_handler(int sig) {
  (void)sig;
  _tvi_resized = 1;
}

void tvi_enable_raw_mode(void) {
  tcgetattr(STDIN_FILENO, &_tvi_orig_termios);
  struct termios raw = _tvi_orig_termios;

  raw.c_lflag &= ~(ECHO | ICANON);
  raw.c_cc[VMIN] = 0;
  raw.c_cc[VTIME] = 1;

  tcsetattr(STDIN_FILENO, TCSAFLUSH, &raw);
}

void tvi_disable_raw_mode(void) {
  tcsetattr(STDIN_FILENO, TCSAFLUSH, &_tvi_orig_termios);
}

void tvi_free(tvi_terminal *info) {
  write(STDOUT_FILENO, SHOW_CURSOR, sizeof(SHOW_CURSOR) - 1);
  write(STDOUT_FILENO, ALT_SCREEN_OFF, sizeof(ALT_SCREEN_OFF) - 1);
  tvi_disable_raw_mode();

  for (int i = 0; i < TVI_FRAME_MAX; ++i) {
    tvi_frame *frame = &info->frames[i];
    if (frame->id == 0)
      continue;
    DELETING_FUNCTIONS[frame->frame_type](frame);
    *frame = (tvi_frame){0};
  }
  tvi_buffer_destroy(&info->writer_buffer);
}

static void _tvi_signal_handler(int sig) {
  write(STDOUT_FILENO, SHOW_CURSOR, sizeof(SHOW_CURSOR) - 1);
  write(STDOUT_FILENO, ALT_SCREEN_OFF, sizeof(ALT_SCREEN_OFF) - 1);
  tcsetattr(STDIN_FILENO, TCSANOW, &_tvi_orig_termios);
  signal(sig, SIG_DFL);
  raise(sig);
}

void tvi_rescale(tvi_terminal *info) {
  struct winsize w;
  if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &w) != -1 && w.ws_row > 0 &&
      w.ws_col > 0) {
    info->height = w.ws_row;
    info->width = w.ws_col;
  }
}

void tvi_init(tvi_terminal *info) {
  struct winsize w;
  if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &w) == -1) {
    perror("ioctl");
  }

  info->height = w.ws_row;
  info->width = w.ws_col;
  info->next_id = 1;
  info->focused = 0;
  info->global_listener = nullptr;
  info->dirty = true;
  tvi_buffer_init(&info->writer_buffer);
  memset(info->frames, 0, sizeof(info->frames));
  tvi_enable_raw_mode();
  write(STDOUT_FILENO, HIDE_CURSOR, sizeof(HIDE_CURSOR) - 1);
  write(STDOUT_FILENO, ALT_SCREEN_ON, sizeof(ALT_SCREEN_ON) - 1);

  struct sigaction sa = {.sa_handler = _tvi_sigwinch_handler};
  sigemptyset(&sa.sa_mask);
  sigaction(SIGWINCH, &sa, nullptr);    // Window resize
  signal(SIGINT, _tvi_signal_handler);  // Ctrl+C
  signal(SIGTERM, _tvi_signal_handler); // kill <pid>
  signal(SIGSEGV, _tvi_signal_handler); // Segfault
  signal(SIGABRT, _tvi_signal_handler); // abort() / failed assert()
}

static void tvi_frame_update_bounds(const tvi_terminal *info, tvi_frame *f) {
  unsigned last_x = info->width - 1;
  unsigned last_y = info->height - 1;
  unsigned x0 = last_x * f->area.left / 100;
  unsigned x1 = last_x * f->area.right / 100;
  unsigned y0 = last_y * f->area.top / 100;
  unsigned y1 = last_y * f->area.bottom / 100;

  f->placement_x = x0 + 1;
  f->placement_y = y0 + 1;
  f->width = x1 > x0 ? x1 - x0 - 1 : 0;
  f->height = y1 > y0 ? y1 - y0 - 1 : 0;
}

static bool _tvi_on_screen(const tvi_frame *frame) {
  return frame->id != 0 && frame->visible;
}

static tvi_frame *_tvi_find(tvi_terminal *info, tvi_id id) {
  if (id == 0)
    return nullptr;
  for (int i = 0; i < TVI_FRAME_MAX; ++i) {
    if (info->frames[i].id == id)
      return &info->frames[i];
  }
  return nullptr;
}

// Takes the first free slot, or returns nullptr if all are in use
static tvi_frame *_tvi_new_frame(tvi_terminal *info, tvi_frame_type type) {
  for (int i = 0; i < TVI_FRAME_MAX; ++i) {
    tvi_frame *frame = &info->frames[i];
    if (frame->id != 0)
      continue;
    *frame = (tvi_frame){.id = info->next_id++, .frame_type = type};
    return frame;
  }
  return nullptr;
}

bool tvi_delete_frame(tvi_terminal *info, tvi_id id) {
  tvi_frame *frame = _tvi_find(info, id);
  if (!frame)
    return false;
  DELETING_FUNCTIONS[frame->frame_type](frame);
  *frame = (tvi_frame){0};
  info->dirty = true;
  return true;
}

static void _tvi_hide_all(tvi_terminal *info) {
  for (int i = 0; i < TVI_FRAME_MAX; ++i) {
    info->frames[i].visible = false;
  }
  info->dirty = true;
}

// Shows a frame in the given area, without hiding any others
bool tvi_place(tvi_terminal *info, tvi_id id, tvi_area area) {
  tvi_frame *frame = _tvi_find(info, id);
  if (!frame)
    return false;
  frame->area = area;
  frame->visible = true;
  tvi_frame_update_bounds(info, frame);
  info->dirty = true;
  return true;
}

// The placement functions hide all other frames. With a bad ID nothing changes
bool tvi_placement_single(tvi_terminal *info, tvi_id id) {
  if (!_tvi_find(info, id))
    return false;
  _tvi_hide_all(info);
  return tvi_place(info, id, (tvi_area){0, 0, 100, 100});
}

bool tvi_placement_half_half(tvi_terminal *info, tvi_id left, tvi_id right) {
  if (left == right || !_tvi_find(info, left) || !_tvi_find(info, right))
    return false;
  _tvi_hide_all(info);
  return tvi_place(info, left, (tvi_area){0, 0, 50, 100}) &&
         tvi_place(info, right, (tvi_area){50, 0, 100, 100});
}

bool tvi_placement_two_left_one_right(tvi_terminal *info, tvi_id top_left,
                                      tvi_id bottom_left, tvi_id right) {
  if (top_left == bottom_left || top_left == right || bottom_left == right)
    return false;
  if (!_tvi_find(info, top_left) || !_tvi_find(info, bottom_left) ||
      !_tvi_find(info, right))
    return false;
  _tvi_hide_all(info);
  return tvi_place(info, top_left, (tvi_area){0, 0, 50, 50}) &&
         tvi_place(info, bottom_left, (tvi_area){0, 50, 50, 100}) &&
         tvi_place(info, right, (tvi_area){50, 0, 100, 100});
}

// Returns 0 if there is no free slot or no memory
tvi_id tvi_create_info(tvi_terminal *info, char const *info_text) {
  char *text = strdup(info_text);
  if (!text)
    return 0;

  tvi_frame *frame = _tvi_new_frame(info, FRAME_TYPE_TEXT);
  if (!frame) {
    free(text);
    return 0;
  }
  frame->frame_data = text;
  return frame->id;
}

bool tvi_set_text(tvi_terminal *info, tvi_id id, char const *new_text) {
  tvi_frame *frame = _tvi_find(info, id);
  if (!frame || frame->frame_type != FRAME_TYPE_TEXT)
    return false;

  char *text = strdup(new_text);
  if (!text)
    return false;
  free(frame->frame_data);
  frame->frame_data = text;
  info->dirty = true;
  return true;
}

tvi_id tvi_create_progress(tvi_terminal *info) {
  float *progress = malloc(sizeof(*progress));
  if (!progress)
    return 0;
  *progress = 0;

  tvi_frame *frame = _tvi_new_frame(info, FRAME_TYPE_PROGRESS_BAR);
  if (!frame) {
    free(progress);
    return 0;
  }
  frame->frame_data = progress;
  return frame->id;
}

bool tvi_set_progress(tvi_terminal *info, tvi_id id, float percent) {
  tvi_frame *frame = _tvi_find(info, id);
  if (!frame || frame->frame_type != FRAME_TYPE_PROGRESS_BAR)
    return false;

  if (!(percent > 0))
    percent = 0;
  if (percent > 100)
    percent = 100;
  *(float *)frame->frame_data = percent;
  info->dirty = true;
  return true;
}

// Copies the options. Returns 0 if there are too many, no free slot or no
// memory
tvi_id tvi_create_choice(tvi_terminal *info, char const *const *options,
                         int count) {
  if (count < 0 || count > TVI_CHOICE_MAXIMUM)
    return 0;

  tvi_frame *frame = _tvi_new_frame(info, FRAME_TYPE_CHOICE);
  if (!frame)
    return 0;

  // calloc, since unused options must be null
  struct tvi_frame_choice_data *data = calloc(1, sizeof(*data));
  if (!data) {
    *frame = (tvi_frame){0};
    return 0;
  }
  frame->frame_data = data;

  for (int i = 0; i < count; ++i) {
    data->options[i] = strdup(options[i]);
    if (!data->options[i]) {
      tvi_delete_frame(info, frame->id);
      return 0;
    }
  }
  return frame->id;
}

// Index of the selected option, or -1 if this isn't a choice frame or it has no
// options
int tvi_get_choice(tvi_terminal *info, tvi_id id) {
  tvi_frame *frame = _tvi_find(info, id);
  if (!frame || frame->frame_type != FRAME_TYPE_CHOICE)
    return -1;

  struct tvi_frame_choice_data *data =
      (struct tvi_frame_choice_data *)frame->frame_data;
  return data->options[0] ? data->selected : -1;
}

bool tvi_set_listener(tvi_terminal *info, tvi_id id,
                      KeyListenerFunction listener) {
  tvi_frame *frame = _tvi_find(info, id);
  if (!frame)
    return false;
  frame->listener = listener;
  info->dirty = true;
  return true;
}

void tvi_set_global_listener(tvi_terminal *info,
                             GlobalListenerFunction listener) {
  info->global_listener = listener;
}

static bool _tvi_takes_keys(const tvi_frame *frame) {
  return _tvi_on_screen(frame) &&
         (frame->listener || KEY_FUNCTIONS[frame->frame_type]);
}

// Focus order: top to bottom, then left to right
static bool _tvi_comes_before(const tvi_frame *a, const tvi_frame *b) {
  if (a->placement_y != b->placement_y)
    return a->placement_y < b->placement_y;
  if (a->placement_x != b->placement_x)
    return a->placement_x < b->placement_x;
  return a < b;
}

static tvi_frame *_tvi_first_key_frame(tvi_terminal *info,
                                       const tvi_frame *after) {
  tvi_frame *first = nullptr;
  for (int i = 0; i < TVI_FRAME_MAX; ++i) {
    tvi_frame *frame = &info->frames[i];
    if (!_tvi_takes_keys(frame))
      continue;
    if (after && !_tvi_comes_before(after, frame))
      continue;
    if (!first || _tvi_comes_before(frame, first))
      first = frame;
  }
  return first;
}

static tvi_frame *_tvi_focused_frame(tvi_terminal *info) {
  tvi_frame *frame = _tvi_find(info, info->focused);
  if (frame && _tvi_takes_keys(frame))
    return frame;
  return _tvi_first_key_frame(info, nullptr);
}

// The frame that gets the keys, or 0 if none does
tvi_id tvi_get_focus(tvi_terminal *info) {
  tvi_frame *frame = _tvi_focused_frame(info);
  return frame ? frame->id : 0;
}

bool tvi_set_focus(tvi_terminal *info, tvi_id id) {
  if (!_tvi_find(info, id))
    return false;
  info->focused = id;
  info->dirty = true;
  return true;
}

void tvi_focus_next(tvi_terminal *info) {
  tvi_frame *current = _tvi_focused_frame(info);
  if (!current)
    return;
  tvi_frame *next = _tvi_first_key_frame(info, current);
  if (!next)
    next = _tvi_first_key_frame(info, nullptr);
  tvi_set_focus(info, next->id);
}

// void _tvi_write_at(tvi_frame* frame, int x_start, int y_start){}

static void _tvi_draw_borders(tvi_terminal *info) {
  tvi_buffer *out = &info->writer_buffer;

  // Escape codes count from 1, so placement_x/y is the line just left of/above
  // the frame
  for (int i = 0; i < TVI_FRAME_MAX; ++i) {
    const tvi_frame *f = &info->frames[i];
    if (!_tvi_on_screen(f) || f->width == 0 || f->height == 0)
      continue;

    tvi_buffer_appendf(out, ESC "[%u;%uH", f->placement_y, f->placement_x + 1);
    tvi_buffer_append_repeat(out, '-', f->width);
    tvi_buffer_appendf(out, ESC "[%u;%uH", f->placement_y + f->height + 1,
                       f->placement_x + 1);
    tvi_buffer_append_repeat(out, '-', f->width);

    for (unsigned r = 1; r <= f->height; ++r) {
      tvi_buffer_appendf(out, ESC "[%u;%uH|", f->placement_y + r,
                         f->placement_x);
      tvi_buffer_appendf(out, ESC "[%u;%uH|", f->placement_y + r,
                         f->placement_x + f->width + 1);
    }
  }

  for (int i = 0; i < TVI_FRAME_MAX; ++i) {
    const tvi_frame *f = &info->frames[i];
    if (!_tvi_on_screen(f) || f->width == 0 || f->height == 0)
      continue;

    unsigned right = f->placement_x + f->width + 1;
    unsigned bottom = f->placement_y + f->height + 1;
    tvi_buffer_appendf(out, ESC "[%u;%uH+", f->placement_y, f->placement_x);
    tvi_buffer_appendf(out, ESC "[%u;%uH+", f->placement_y, right);
    tvi_buffer_appendf(out, ESC "[%u;%uH+", bottom, f->placement_x);
    tvi_buffer_appendf(out, ESC "[%u;%uH+", bottom, right);
  }
}

static void _tvi_present(tvi_terminal *info) {
  const char *data = info->writer_buffer.memory;
  size_t left = info->writer_buffer.size;
  while (left > 0) {
    ssize_t written = write(STDOUT_FILENO, data, left);
    if (written < 0) {
      if (errno == EINTR)
        continue; // Interrupted by a resize
      break;
    }
    data += written;
    left -= (size_t)written;
  }
  tvi_buffer_clear(&info->writer_buffer);
}

void tvi_render(tvi_terminal *info) {
  if (_tvi_resized) {
    _tvi_resized = 0;
    tvi_rescale(info);
    for (int i = 0; i < TVI_FRAME_MAX; ++i) {
      if (_tvi_on_screen(&info->frames[i]))
        tvi_frame_update_bounds(info, &info->frames[i]);
    }
    info->dirty = true;
  }
  if (!info->dirty)
    return;

  tvi_buffer_append(&info->writer_buffer, CLEAR, sizeof(CLEAR) - 1);
  _tvi_draw_borders(info);
  for (int i = 0; i < TVI_FRAME_MAX; ++i) {
    tvi_frame *frame = &info->frames[i];
    if (!_tvi_on_screen(frame))
      continue;
    DRAWING_FUNCTIONS[frame->frame_type](info, frame);
  }
  _tvi_present(info);
  info->dirty = false;
}

void tvi_key_react(tvi_terminal *info, void *data) {
  tvi_key_response key = tvi_read_key();
  if (key.key == KEY_NONE)
    return;

  if (info->global_listener && info->global_listener(info, key, data))
    return;

  tvi_frame *frame = _tvi_focused_frame(info);
  if (!frame)
    return;

  KeyFunction built_in = KEY_FUNCTIONS[frame->frame_type];
  if (built_in)
    built_in(info, frame, key);
  if (frame->listener)
    frame->listener(info, frame, key, data);
}

void tvi_run(tvi_terminal *term, void *data) {
  tvi_render(term);
  tvi_key_react(term, data);
}
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>


typedef struct {
    size_t size;
    size_t capacity;
    char* memory;
} tvi_buffer;


void tvi_buffer_init(tvi_buffer* buffer){
    buffer->size = 0;
    buffer->capacity = 256;
    buffer->memory = malloc(256);
}

void tvi_buffer_destroy(tvi_buffer *buffer) {
    free(buffer->memory);
    buffer->memory = nullptr;
    buffer->size = 0;
    buffer->capacity = 0;
}

bool tvi_buffer_reserve(tvi_buffer *buffer, size_t extra) {
    if (buffer->size + extra <= buffer->capacity) return true;

    size_t new_cap = buffer->capacity ? buffer->capacity : 256;
    while (new_cap < buffer->size + extra) {
        new_cap *= 2;
    }

    char *new_mem = realloc(buffer->memory, new_cap);
    if (!new_mem) return false;

    buffer->memory = new_mem;
    buffer->capacity = new_cap;
    return true;
}

bool tvi_buffer_push_back(tvi_buffer *buffer, char c) {
    if (!tvi_buffer_reserve(buffer, 1)) return false;
    buffer->memory[buffer->size++] = c;
    return true;
}

bool tvi_buffer_append(tvi_buffer *buffer, const char *data, size_t len) {
    if (!tvi_buffer_reserve(buffer, len)) return false;
    memcpy(buffer->memory + buffer->size, data, len);
    buffer->size += len;
    return true;
}

bool tvi_buffer_append_repeat(tvi_buffer *buffer, char c, size_t count) {
    if (!tvi_buffer_reserve(buffer, count)) return false;
    memset(buffer->memory + buffer->size, c, count);
    buffer->size += count;
    return true;
}

bool tvi_buffer_appendf(tvi_buffer *buffer, const char *fmt, ...) {
    va_list args;
    va_start(args, fmt);
    int needed = vsnprintf(nullptr, 0, fmt, args);
    va_end(args);

    if (needed < 0 || !tvi_buffer_reserve(buffer, (size_t)needed + 1)) return false;

    va_start(args, fmt);
    vsnprintf(buffer->memory + buffer->size, (size_t)needed + 1, fmt, args);
    va_end(args);

    buffer->size += (size_t)needed;
    return true;
}

char* tvi_buffer_data(tvi_buffer* buffer) {return buffer->memory;}

void tvi_buffer_clear(tvi_buffer *buffer) {
    buffer->size = 0;
}
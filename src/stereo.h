#pragma once

#include <stdbool.h>
#include <stdio.h>

#include <string.h>

/* Wire values shared by the controller, fixed-route startup and optional GUI. */
#define STEREO_NEUTRAL "100:0:0:0:0:0:0"
enum { STEREO_BYTES = 32 };
struct stereo {
    int width, balance, swap, left_us, right_us, invert_left, invert_right;
};

static inline bool format_stereo(char text[STEREO_BYTES], const struct stereo *t)
{
    int n = snprintf(text, STEREO_BYTES, "%d:%d:%d:%d:%d:%d:%d", t->width, t->balance, t->swap,
                     t->left_us, t->right_us, t->invert_left, t->invert_right);
    return n > 0 && n < STEREO_BYTES;
}

static inline bool parse_stereo(const char *text, struct stereo *t)
{
    /* Bound each conversion before checking the exact canonical representation. */
    if (!text || sscanf(text, "%3d:%4d:%1d:%5d:%5d:%1d:%1d", &t->width, &t->balance, &t->swap,
                        &t->left_us, &t->right_us, &t->invert_left, &t->invert_right) != 7 ||
        t->width < 0 || t->width > 200 || t->balance < -100 || t->balance > 100 || t->swap < 0 || t->swap > 1 ||
        t->left_us < 0 || t->left_us > 20000 || t->right_us < 0 || t->right_us > 20000 ||
        t->invert_left < 0 || t->invert_left > 1 || t->invert_right < 0 || t->invert_right > 1)
        return false;
    char canonical[STEREO_BYTES];
    return format_stereo(canonical, t) && strcmp(text, canonical) == 0;
}

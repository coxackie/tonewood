#pragma once

#include <math.h>
#include <stdbool.h>
#include <string.h>

enum { MAX_BANDS = 32, GRAPHIC_BANDS = 10 };
constexpr double BAND_MIN_Q = 0.1;
constexpr double BAND_MAX_Q = 20;
constexpr double PASS_MAX_Q = 2;
constexpr double BAND_MAX_DB = 24;

enum shape { PEAK, LOW_SHELF, HIGH_SHELF, HIGH_PASS, LOW_PASS, NOTCH, SHAPES };
static const char *const band_kinds[] = { "pk", "ls", "hs", "hp", "lp", "no" };
static_assert(sizeof band_kinds / sizeof *band_kinds == SHAPES);
#define PASS_Q "0.70710678"

static inline enum shape band_shape(const char *kind)
{
    for (int i = 0; i < SHAPES; i++)
        if (!strcmp(kind, band_kinds[i])) return i;
    return SHAPES;
}

static inline bool has_gain(enum shape type)
{
    return type == PEAK || type == LOW_SHELF || type == HIGH_SHELF;
}

static inline double max_q(enum shape type)
{
    /* Pass filters can boost at cutoff by 20 log10(Q) despite having no gain control. */
    return type == HIGH_PASS || type == LOW_PASS ? PASS_MAX_Q : BAND_MAX_Q;
}

static inline bool valid_band(enum shape type, double hz, double db, double q)
{
    if (type == SHAPES || !(q >= BAND_MIN_Q && q <= max_q(type))) return false;
    /* Keep the new biquads away from float-rounded poles at DC and Nyquist. */
    if (!has_gain(type)) return hz >= 20 && hz <= 20000 && db == 0;
    return hz > 0 && hz < 22050 && (float)hz > 0 && (float)hz < 22050 &&
           db >= -BAND_MAX_DB && db <= BAND_MAX_DB;
}

/* An AutoEq export rounds both low centres and every Q. Never silently
 * move an imported peak or snap its gain to make it fit a slider. */
static inline bool graphic_band(unsigned i, bool rounded, const char *kind, double hz, double db, double q)
{
    double centre = 31.25 * (1u << i);
    return !strcmp(kind, "pk") && hz == (rounded ? floor(centre) : centre) &&
           fabs(db) <= 12 && db == round(db * 10) / 10 && (float)q == (rounded ? 1.41f : 1.41421356f);
}

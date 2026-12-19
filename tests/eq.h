#pragma once
#include "audio.h"

#define PROFILE "/tmp/parametric.txt"
#define FIXED "/tmp/graphic.txt"
extern const double graphic_gains[10];
void write_eq_fixtures(void);
typedef struct { const char *kind; double hz, gain, q; } Band; /* PK, LSC, HSC */
typedef struct { double preamp; int count; Band bands[80]; } Profile;
Profile parse_profile(const char *path, int rate);
double expected_db(int rate, double hz, const Profile *profile);
/* Caller provides 481 + 80 doubles for the log grid including band centres. */
int frequency_grid(const Profile *profile, double *hz);
void capture_curve(int rate, const double *hz, int count, double *db, bool via_default);
void check_response(int rate, const Profile *profile, bool via_default);
double spectrum_db(const double *data, int count, int rate, double hz);

#pragma once
#include "eq.h"

enum { DRY, TONE, REVERB, BOTH }; /* REVERB is the room IR only */
#define TONE_PROFILE ((Profile){0, 3, {{"PK",1300,6,1},{"PK",4100,-3,1.4},{"PK",8500,2,.8}}})
Tap *reflections(int rate); /* owned, rate/10 taps */
void write_reflections(const char *path, int rate);
Impulse *tone_reference(int rate); /* owned; also writes reference.raw */
void configure(int mode, int previous); /* previous = -1 for full install */
void calibrate(int rate);
void payload(int count); /* generates three physical track files */
#define TRACKS ARGS("track-0.raw", "track-1.raw", "track-2.raw")
unsigned char *verify_payload(int count, int mode); /* owned, count + WINDOW masks; -1 skips fixed mode */
/* mode: direct, combined, controller or bypass. Only controller needs route and expected gains. */
void live_rate(const char *mode, const char *route, double db48000, double db44100);

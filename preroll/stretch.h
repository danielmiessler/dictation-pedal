// Catch-up playback for the preroll bridge: while the app is well behind real time,
// play the backlog faster with the pitch kept (WSOLA: overlapping 20 ms windows, each
// placed where it lines up best with the last), so the stop after release waits less.
// When the app is nearly caught up the same code plays the ring sample for sample.
#pragma once
#include <stdint.h>

#define CATCHUP_SPEED 1.3f   // playback rate while a little behind
#define CATCHUP_MAX 1.6f     // and at CATCHUP_FULL_MS behind or more, ramping linearly between
#define CATCHUP_FULL_MS 1000
#define CATCHUP_ON_MS 200    // start catching up above this backlog
#define CATCHUP_OFF_MS 50    // and stop below this one

typedef struct {
  int hs, n, tol;           // hop (10 ms), window (2 hops), search reach (5 ms), in samples
  int onAt, offAt, fullAt;  // backlog thresholds in samples
  float *win, *tail;        // periodic Hann window (n); previous window's second half (hs)
  uint64_t nextPos;         // where the next window nominally starts in the ring
  uint64_t prevSeg;         // where the previous window started
  int havePrev, fast;
  uint64_t played;          // ring index played through
  uint64_t saved;           // samples consumed beyond those played out (time saved)
} Stretch;

// Allocates for a sample rate. Not real-time safe; call before the units start.
int stretch_init(Stretch *s, double rate);
// Restarts at a ring position, dropping the overlap state. Real-time safe.
void stretch_reset(Stretch *s, uint64_t pos);
// The speed for a backlog of this many samples, with hysteresis. Real-time safe.
float stretch_speed(Stretch *s, uint64_t backlog);
// Writes the next hop (s->hs samples) into out, reading ring[0..len) up to write
// position w. Returns 0 and writes nothing when the ring does not hold enough yet.
int stretch_hop(Stretch *s, const float *ring, uint64_t len, uint64_t w, float speed, float *out);

#include "stretch.h"
#include <math.h>
#include <stdlib.h>

int stretch_init(Stretch *s, double rate) {
  int hs = (int)(rate / 100);
  if (hs < 16) return -1;
  if (s->hs != hs) {
    free(s->win); free(s->tail);
    s->win = malloc(sizeof(float) * 2 * hs);
    s->tail = malloc(sizeof(float) * hs);
    if (!s->win || !s->tail) return -1;
    // Periodic Hann: two windows a hop apart sum to exactly 1, so at speed 1 the
    // overlap-add returns the input unchanged.
    for (int i = 0; i < 2 * hs; i++) s->win[i] = 0.5f - 0.5f * cosf((float)(2 * M_PI * i / (2 * hs)));
  }
  s->hs = hs;
  s->n = 2 * hs;
  s->tol = hs / 2;
  s->onAt = (int)(rate * CATCHUP_ON_MS / 1000);
  s->offAt = (int)(rate * CATCHUP_OFF_MS / 1000);
  s->fullAt = (int)(rate * CATCHUP_FULL_MS / 1000);
  stretch_reset(s, 0);
  return 0;
}

void stretch_reset(Stretch *s, uint64_t pos) {
  s->nextPos = s->played = pos;
  s->prevSeg = 0;
  s->havePrev = s->fast = 0;
  s->saved = 0;
}

float stretch_speed(Stretch *s, uint64_t backlog) {
  if (s->fast && backlog < (uint64_t)s->offAt) s->fast = 0;
  else if (!s->fast && backlog > (uint64_t)s->onAt) s->fast = 1;
  if (!s->fast) return 1.0f;
  // Far behind plays faster: CATCHUP_SPEED up to the on threshold, CATCHUP_MAX from fullAt.
  if (backlog <= (uint64_t)s->onAt) return CATCHUP_SPEED;
  if (backlog >= (uint64_t)s->fullAt) return CATCHUP_MAX;
  float f = (float)(backlog - s->onAt) / (float)(s->fullAt - s->onAt);
  return CATCHUP_SPEED + f * (CATCHUP_MAX - CATCHUP_SPEED);
}

static inline float at(const float *ring, uint64_t len, uint64_t i) { return ring[i % len]; }

int stretch_hop(Stretch *s, const float *ring, uint64_t len, uint64_t w, float speed, float *out) {
  int hs = s->hs;
  // A window that does not simply continue the last one is placed by search: speeding
  // up, or after the caller skipped a pause.
  int search = s->havePrev && (speed > 1.0f || s->nextPos != s->prevSeg + hs);
  uint64_t lo = s->nextPos, hi = s->nextPos;
  if (search) {
    lo = s->nextPos > (uint64_t)s->tol ? s->nextPos - s->tol : 0;
    if (lo <= s->prevSeg) lo = s->prevSeg + 1;  // never replay from before the last window
    hi = s->nextPos + s->tol;
  }
  if (hi < lo) hi = lo;
  if (w < hi + s->n) return 0;

  uint64_t seg = lo;
  if (search && hi > lo) {
    // The best place is where the new window's first half looks most like the audio
    // that naturally follows the last window, so the overlap adds in phase.
    uint64_t ref = s->prevSeg + hs;
    float best = -INFINITY;
    for (uint64_t c = lo; c <= hi; c++) {
      float dot = 0, en = 1e-9f;
      for (int j = 0; j < hs; j += 2) {
        float x = at(ring, len, c + j);
        dot += x * at(ring, len, ref + j);
        en += x * x;
      }
      float score = dot / sqrtf(en);
      if (score > best) { best = score; seg = c; }
    }
  }

  for (int j = 0; j < hs; j++) {
    float prev = s->havePrev ? s->tail[j] : 0.0f;
    out[j] = prev + s->win[j] * at(ring, len, seg + j);
    s->tail[j] = s->win[j + hs] * at(ring, len, seg + hs + j);
  }
  s->prevSeg = seg;
  s->havePrev = 1;
  if (speed > 1.0f) {
    uint64_t step = (uint64_t)lroundf(speed * hs);
    s->nextPos += step;
    s->saved += step - hs;
  } else {
    s->nextPos = seg + hs;
  }
  if (seg + hs > s->played) s->played = seg + hs;
  return 1;
}

// Offline check of the catch-up engine, no audio devices:
//   clang -O2 -I.. stretch_check.c ../stretch.c -o /tmp/stretch_check && /tmp/stretch_check
// Exits 0 when every check passes.
#include "../stretch.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

#define RATE 48000
static int fails;
#define CHECK(c, ...) do { if (c) printf("ok   "); else { printf("FAIL "); fails++; } printf(__VA_ARGS__); printf("\n"); } while (0)

// A voice-like test signal: a 120 Hz fundamental with two harmonics.
static float voice(double t) {
  double ph = 2 * M_PI * 120 * t;
  return (float)(0.5 * sin(ph) + 0.25 * sin(2 * ph) + 0.12 * sin(3 * ph));
}

// Fundamental in Hz from the autocorrelation peak of a 100 ms stretch, 70 to 400 Hz.
static double pitchAt(const float *x) {
  int best = 0; double bestR = -1;
  for (int lag = RATE / 400; lag <= RATE / 70; lag++) {
    double r = 0, e = 1e-12;
    for (int i = 0; i < RATE / 10; i++) { r += x[i] * x[i + lag]; e += x[i + lag] * x[i + lag]; }
    r /= sqrt(e);
    if (r > bestR) { bestR = r; best = lag; }
  }
  return (double)RATE / best;
}

static double rms(const float *x, int n) { double e = 0; for (int i = 0; i < n; i++) e += x[i] * x[i]; return sqrt(e / n); }

int main(void) {
  uint64_t len = RATE * 4;
  float *ring = malloc(sizeof(float) * len), *out = malloc(sizeof(float) * len), hop[RATE / 100];
  for (uint64_t i = 0; i < len; i++) ring[i] = voice((double)i / RATE) + 0.01f * ((float)(rand() % 1000) / 1000 - 0.5f);

  Stretch s = {0};
  CHECK(stretch_init(&s, RATE) == 0, "init at 48 kHz: hop %d, window %d", s.hs, s.n);

  // 1. At speed 1 the output is the input, sample for sample, after the first hop.
  int n = 0;
  while (stretch_hop(&s, ring, len, len, 1.0f, hop)) for (int j = 0; j < s.hs; j++) out[n++] = hop[j];
  double maxErr = 0;
  for (int i = s.hs; i < n; i++) maxErr = fmax(maxErr, fabs(out[i] - ring[i]));
  CHECK(maxErr < 1e-5, "speed 1 reproduces the input (max error %.2g over %d samples)", maxErr, n);

  // 2. At catch-up speed it uses input 1.3x faster than it plays.
  stretch_reset(&s, 0);
  n = 0;
  while (stretch_hop(&s, ring, len, len, CATCHUP_SPEED, hop)) for (int j = 0; j < s.hs; j++) out[n++] = hop[j];
  double ratio = (double)s.nextPos / n;
  CHECK(fabs(ratio - CATCHUP_SPEED) < 0.02, "plays %.3fx real time (want %.2f)", ratio, CATCHUP_SPEED);
  CHECK(s.played <= s.nextPos + s.tol + s.hs && s.played > s.nextPos - s.n, "played position %llu tracks the input (%llu)", s.played, s.nextPos);

  // 3. The pitch is kept: the fundamental matches the input along the output.
  double worst = 0;
  for (int k = 1; k < 10; k++) {
    int o = k * RATE / 5;
    worst = fmax(worst, fabs(pitchAt(out + o) / 120.0 - 1));
  }
  CHECK(worst < 0.03, "pitch kept: worst drift %.1f%% across 9 points", worst * 100);
  double level = rms(out + s.hs, n - s.hs) / rms(ring, RATE * 2);
  CHECK(fabs(level - 1) < 0.1, "loudness kept: %.2f of the input", level);

  // 4. No clicks: no step between samples much larger than the input's own.
  double maxStepIn = 0, maxStepOut = 0;
  for (int i = 1; i < RATE * 2; i++) maxStepIn = fmax(maxStepIn, fabs(ring[i] - ring[i - 1]));
  for (int i = s.hs + 1; i < n; i++) maxStepOut = fmax(maxStepOut, fabs(out[i] - out[i - 1]));
  CHECK(maxStepOut < maxStepIn * 1.6, "no clicks: largest step %.3f vs input %.3f", maxStepOut, maxStepIn);

  // 5. Hysteresis: on above 300 ms of backlog, off below 150 ms.
  stretch_reset(&s, 0);
  int a = stretch_speed(&s, RATE * 0.2) == 1.0f, b = stretch_speed(&s, RATE * 0.31) > 1.0f;
  int c = stretch_speed(&s, RATE * 0.2) > 1.0f, d = stretch_speed(&s, RATE * 0.14) == 1.0f;
  CHECK(a && b && c && d, "speeds up above 300 ms, holds at 200 ms, slows below 150 ms");

  // 6. It never reads past the write position.
  stretch_reset(&s, 0);
  int produced = stretch_hop(&s, ring, len, s.n - 1, 1.0f, hop);
  CHECK(!produced, "waits when the ring holds less than one window");

  printf("%s\n", fails ? "FAILED" : "all passed");
  return fails ? 1 : 0;
}

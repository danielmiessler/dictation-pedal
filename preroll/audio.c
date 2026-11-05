// Real-time half of DictationPreroll: capture the mic into a ring buffer, play the ring
// to the loopback device, and answer read-only questions about the app's input.
// The audio callbacks run on CoreAudio's real-time threads, so they live here in C:
// no allocation, no locks, only atomics.
#include "audio.h"
#include "stretch.h"
#include <AudioToolbox/AudioToolbox.h>
#include <CoreAudio/CoreAudio.h>
#include <libproc.h>
#include <mach/mach_time.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <math.h>

extern void goAudioChanged(void);

static float *ring;
static uint64_t ringLen;
static _Atomic uint64_t writePos, readPos, firstAudioAt;
static _Atomic int flowing;
static AudioUnit inUnit, outUnit;
static AudioDeviceID inDev, outDev;
static AudioBufferList *inList;
static UInt32 inMax = 8192;
static Float64 rate;

// Catch-up playback (stretch.c). Only the output callback touches it once the units
// run; the Go side asks for a jump through jumpTo.
static Stretch st;
static float *hopBuf;
static int hopIdx;
#define NO_JUMP UINT64_MAX
static _Atomic uint64_t jumpTo = NO_JUMP;

static AudioObjectPropertyAddress addr(AudioObjectPropertySelector s, AudioObjectPropertyScope sc) {
  AudioObjectPropertyAddress a = {s, sc, kAudioObjectPropertyElementMain};
  return a;
}

// Room noise floor in dBFS, tracked from the capture: it drops at once to a quieter
// buffer and rises about 1 dB a second. A block counts as silence below floor + 12 dB,
// and never above -35 dBFS, where speech lives.
static _Atomic float noiseFloor = -60.0f;
#define DIGITAL_SILENCE_DB -100.0f
#define PAUSE_BLOCKS 25  // 250 ms of 10 ms blocks: shorter silences are part of speech
static _Atomic uint64_t skipped, sped;

static float blockDb(uint64_t from, uint64_t len) {
  float sum = 0;
  for (uint64_t i = 0; i < len; i++) { float s = ring[(from + i) % ringLen]; sum += s * s; }
  return 10.0f * log10f(sum / len + 1e-12f);
}

static int silentBlock(uint64_t from, uint64_t len) {
  float limit = fminf(atomic_load(&noiseFloor) + 12.0f, -35.0f);
  return blockDb(from, len) < limit;
}

static OSStatus onInput(void *ref, AudioUnitRenderActionFlags *flags, const AudioTimeStamp *ts,
                        UInt32 bus, UInt32 frames, AudioBufferList *unused) {
  if (frames > inMax) return noErr;
  inList->mBuffers[0].mDataByteSize = frames * sizeof(float);
  OSStatus st = AudioUnitRender(inUnit, flags, ts, 1, frames, inList);
  if (st) return st;
  uint64_t w = atomic_load(&writePos);
  const float *src = inList->mBuffers[0].mData;
  for (UInt32 i = 0; i < frames; i++) ring[(w + i) % ringLen] = src[i];
  atomic_store(&writePos, w + frames);
  // A mic delivers buffers of digital zeros as it starts. Letting those set the floor
  // pinned it near -120 dBFS, so no real pause counted as silence and the catch-up
  // never ran. Only buffers with real room tone move the floor.
  float db = blockDb(w, frames), floor = atomic_load(&noiseFloor);
  if (db > DIGITAL_SILENCE_DB) atomic_store(&noiseFloor, db < floor ? db : floor + 0.01f);
  uint64_t none = 0;
  atomic_compare_exchange_strong(&firstAudioAt, &none, mach_absolute_time());
  return noErr;
}

static OSStatus onOutput(void *ref, AudioUnitRenderActionFlags *flags, const AudioTimeStamp *ts,
                         UInt32 bus, UInt32 frames, AudioBufferList *io) {
  float *out = io->mBuffers[0].mData;
  UInt32 ch = io->mBuffers[0].mNumberChannels;
  uint64_t w = atomic_load(&writePos), jump = atomic_exchange(&jumpTo, NO_JUMP);
  if (jump != NO_JUMP) { stretch_reset(&st, jump); hopIdx = st.hs; }
  if (w - st.nextPos > ringLen) { stretch_reset(&st, w - ringLen); hopIdx = st.hs; }  // fell a whole ring behind
  int flow = atomic_load(&flowing);
  // The app hears the dictation behind real time. Skipping silent stretches while
  // behind lets it catch up during pauses, so the stop after release waits less.
  // A block is cut only when it starts a run of PAUSE_BLOCKS silent blocks, so only
  // real pauses shrink: the short gaps between and inside words (stop consonants,
  // soft fricatives under floor + 12 dB) are speech the transcriber needs. Cutting
  // two-block gaps cost about 0.4 s of in-speech audio per dictation (2026-10-29).
  // Never the last 50 ms of backlog.
  uint64_t block = (uint64_t)(rate / 100), keep = (uint64_t)(rate / 20);
  for (int n = 0; flow && block && n < 8 && w - st.nextPos > keep + PAUSE_BLOCKS * block; n++) {
    int pause = 1;
    for (int k = PAUSE_BLOCKS - 1; k >= 0 && pause; k--) pause = silentBlock(st.nextPos + k * block, block);
    if (!pause) break;
    st.nextPos += block;
    atomic_fetch_add(&skipped, block);
  }
  // Speech while still behind plays at CATCHUP_SPEED with its pitch kept, so the
  // backlog shrinks while the principal talks; near real time it plays unchanged.
  for (UInt32 i = 0; i < frames; i++) {
    float s = 0;
    if (flow && hopIdx >= st.hs) {
      float speed = stretch_speed(&st, w - st.nextPos);
      if (stretch_hop(&st, ring, ringLen, w, speed, hopBuf)) hopIdx = 0;
    }
    if (flow && hopIdx < st.hs) s = hopBuf[hopIdx++];
    for (UInt32 c = 0; c < ch; c++) out[i * ch + c] = s;
  }
  atomic_store(&readPos, st.played);
  atomic_store(&sped, st.saved);
  return noErr;
}

static _Atomic int listDirty = 1;

static OSStatus onChange(AudioObjectID o, UInt32 n, const AudioObjectPropertyAddress *a, void *c) {
  goAudioChanged();
  return noErr;
}

static OSStatus onProcessList(AudioObjectID o, UInt32 n, const AudioObjectPropertyAddress *a, void *c) {
  atomic_store(&listDirty, 1);
  goAudioChanged();
  return noErr;
}

static int getName(AudioObjectID o, AudioObjectPropertySelector sel, char *buf, int len) {
  AudioObjectPropertyAddress a = addr(sel, kAudioObjectPropertyScopeGlobal);
  CFStringRef s = NULL;
  UInt32 sz = sizeof s;
  buf[0] = 0;
  if (AudioObjectGetPropertyData(o, &a, 0, NULL, &sz, &s) || !s) return -1;
  CFStringGetCString(s, buf, len, kCFStringEncodingUTF8);
  CFRelease(s);
  return 0;
}

int deviceName(unsigned int dev, char *buf, int len) { return getName(dev, kAudioObjectPropertyName, buf, len); }
int deviceUID(unsigned int dev, char *buf, int len) { return getName(dev, kAudioDevicePropertyDeviceUID, buf, len); }

unsigned int defaultInput(void) {
  AudioObjectPropertyAddress a = addr(kAudioHardwarePropertyDefaultInputDevice, kAudioObjectPropertyScopeGlobal);
  AudioDeviceID d = 0;
  UInt32 sz = sizeof d;
  AudioObjectGetPropertyData(kAudioObjectSystemObject, &a, 0, NULL, &sz, &d);
  return d;
}

unsigned int deviceForUID(const char *uid) {
  CFStringRef s = CFStringCreateWithCString(NULL, uid, kCFStringEncodingUTF8);
  AudioObjectPropertyAddress a = addr(kAudioHardwarePropertyTranslateUIDToDevice, kAudioObjectPropertyScopeGlobal);
  AudioDeviceID d = 0;
  UInt32 sz = sizeof d;
  OSStatus st = AudioObjectGetPropertyData(kAudioObjectSystemObject, &a, sizeof s, &s, &sz, &d);
  CFRelease(s);
  return st ? 0 : d;
}

static AudioUnit newHAL(void) {
  AudioComponentDescription d = {kAudioUnitType_Output, kAudioUnitSubType_HALOutput, kAudioUnitManufacturer_Apple, 0, 0};
  AudioUnit u = NULL;
  AudioComponent comp = AudioComponentFindNext(NULL, &d);
  if (!comp || AudioComponentInstanceNew(comp, &u)) return NULL;
  return u;
}

static void disposeUnits(void) {
  if (inUnit) { AudioOutputUnitStop(inUnit); AudioUnitUninitialize(inUnit); AudioComponentInstanceDispose(inUnit); inUnit = NULL; }
  if (outUnit) { AudioOutputUnitStop(outUnit); AudioUnitUninitialize(outUnit); AudioComponentInstanceDispose(outUnit); outUnit = NULL; }
  inDev = outDev = 0;
}

// Builds (or keeps) the capture unit on mic and the playback unit on loopback.
// Returns 0, or a negative step number that failed.
int prepare(unsigned int mic, unsigned int loopback) {
  if (inUnit && outUnit && mic == inDev && loopback == outDev) return 0;
  disposeUnits();
  if (!inList) {
    inList = malloc(sizeof(AudioBufferList));
    inList->mNumberBuffers = 1;
    inList->mBuffers[0].mNumberChannels = 1;
    inList->mBuffers[0].mData = malloc(inMax * sizeof(float));
  }
  UInt32 one = 1, zero = 0;
  if (!(inUnit = newHAL())) return -1;
  AudioUnitSetProperty(inUnit, kAudioOutputUnitProperty_EnableIO, kAudioUnitScope_Input, 1, &one, sizeof one);
  AudioUnitSetProperty(inUnit, kAudioOutputUnitProperty_EnableIO, kAudioUnitScope_Output, 0, &zero, sizeof zero);
  AudioDeviceID m = mic;
  if (AudioUnitSetProperty(inUnit, kAudioOutputUnitProperty_CurrentDevice, kAudioUnitScope_Global, 0, &m, sizeof m)) return -2;
  AudioStreamBasicDescription dev;
  UInt32 sz = sizeof dev;
  if (AudioUnitGetProperty(inUnit, kAudioUnitProperty_StreamFormat, kAudioUnitScope_Input, 1, &dev, &sz)) return -3;
  rate = dev.mSampleRate;
  AudioStreamBasicDescription f = {0};
  f.mSampleRate = rate;
  f.mFormatID = kAudioFormatLinearPCM;
  f.mFormatFlags = kAudioFormatFlagIsFloat | kAudioFormatFlagIsPacked;
  f.mFramesPerPacket = 1;
  f.mChannelsPerFrame = 1;
  f.mBitsPerChannel = 32;
  f.mBytesPerFrame = f.mBytesPerPacket = 4;
  if (AudioUnitSetProperty(inUnit, kAudioUnitProperty_StreamFormat, kAudioUnitScope_Output, 1, &f, sizeof f)) return -4;
  AudioUnitSetProperty(inUnit, kAudioUnitProperty_MaximumFramesPerSlice, kAudioUnitScope_Global, 0, &inMax, sizeof inMax);
  AURenderCallbackStruct icb = {onInput, NULL};
  if (AudioUnitSetProperty(inUnit, kAudioOutputUnitProperty_SetInputCallback, kAudioUnitScope_Global, 0, &icb, sizeof icb)) return -5;
  if (AudioUnitInitialize(inUnit)) return -6;

  if (!(outUnit = newHAL())) return -7;
  AudioDeviceID l = loopback;
  if (AudioUnitSetProperty(outUnit, kAudioOutputUnitProperty_CurrentDevice, kAudioUnitScope_Global, 0, &l, sizeof l)) return -8;
  f.mChannelsPerFrame = 2;  // same mono sample on both channels
  f.mBytesPerFrame = f.mBytesPerPacket = 8;
  if (AudioUnitSetProperty(outUnit, kAudioUnitProperty_StreamFormat, kAudioUnitScope_Input, 0, &f, sizeof f)) return -9;
  AURenderCallbackStruct ocb = {onOutput, NULL};
  if (AudioUnitSetProperty(outUnit, kAudioUnitProperty_SetRenderCallback, kAudioUnitScope_Input, 0, &ocb, sizeof ocb)) return -10;
  if (AudioUnitInitialize(outUnit)) return -11;

  uint64_t want = (uint64_t)(rate * 120);  // two minutes of backlog room
  if (ringLen != want) { free(ring); ring = calloc(want, sizeof(float)); ringLen = want; }
  if (stretch_init(&st, rate)) return -12;
  free(hopBuf);
  if (!(hopBuf = calloc(st.hs, sizeof(float)))) return -13;
  hopIdx = st.hs;
  inDev = mic;
  outDev = loopback;
  return 0;
}

// Starts capture first (it is the part racing the speaker), then playback.
int startUnits(int flow) {
  atomic_store(&writePos, 0);
  atomic_store(&readPos, 0);
  atomic_store(&firstAudioAt, 0);
  atomic_store(&skipped, 0);
  atomic_store(&sped, 0);
  atomic_store(&jumpTo, NO_JUMP);
  stretch_reset(&st, 0);
  hopIdx = st.hs;
  atomic_store(&flowing, flow);
  if (AudioOutputUnitStart(inUnit)) return -1;
  if (AudioOutputUnitStart(outUnit)) { AudioOutputUnitStop(inUnit); return -2; }
  return 0;
}

void stopUnits(void) {
  if (inUnit) AudioOutputUnitStop(inUnit);
  if (outUnit) AudioOutputUnitStop(outUnit);
  atomic_store(&flowing, 0);
}

void setFlowing(int on) { atomic_store(&flowing, on); }
// Drops everything captured so far: a new press starts its dictation here.
void skipToNow(void) {
  uint64_t w = atomic_load(&writePos);
  atomic_store(&readPos, w);
  atomic_store(&jumpTo, w);
}
unsigned long long written(void) { return atomic_load(&writePos); }
unsigned long long played(void) { return atomic_load(&readPos); }
double sampleRate(void) { return rate; }

// Nanoseconds on the uptime clock when the first captured buffer arrived; 0 before.
unsigned long long firstAudioNs(void) {
  uint64_t t = atomic_load(&firstAudioAt);
  if (!t) return 0;
  mach_timebase_info_data_t tb;
  mach_timebase_info(&tb);
  return t * tb.numer / tb.denom;
}

unsigned long long uptimeNs(void) { return clock_gettime_nsec_np(CLOCK_UPTIME_RAW); }

// The app the bridge plays to, matched by a fragment of its executable path. Set from
// Go when the engine changes; a change rebuilds the process list on the next poll.
static char readerPath[128] = "/Typeless.app/";
void setReader(const char *fragment) {
  if (!strcmp(readerPath, fragment)) return;
  strlcpy(readerPath, fragment, sizeof readerPath);
  atomic_store(&listDirty, 1);
}

static int isReader(AudioObjectID o) {
  AudioObjectPropertyAddress a = addr(kAudioProcessPropertyPID, kAudioObjectPropertyScopeGlobal);
  pid_t pid = 0;
  UInt32 sz = sizeof pid;
  if (AudioObjectGetPropertyData(o, &a, 0, NULL, &sz, &pid) || !pid) return 0;
  char path[PROC_PIDPATHINFO_MAXSIZE];
  if (proc_pidpath(pid, path, sizeof path) <= 0) return 0;
  return strstr(path, readerPath) != NULL;
}

static AudioObjectID watched[128], readers[16];
static int nWatched, nReaders;

// Returns 1 if any app process has input running. The list of the app's
// process objects is rebuilt only when CoreAudio's process list changes, so this
// is cheap enough to poll every few milliseconds.
int appReading(void) {
  AudioObjectPropertyAddress ra = addr(kAudioProcessPropertyIsRunningInput, kAudioObjectPropertyScopeGlobal);
  if (atomic_exchange(&listDirty, 0)) {
    AudioObjectPropertyAddress la = addr(kAudioHardwarePropertyProcessObjectList, kAudioObjectPropertyScopeGlobal);
    AudioObjectID objs[512];
    UInt32 sz = sizeof objs;
    nReaders = 0;
    if (!AudioObjectGetPropertyData(kAudioObjectSystemObject, &la, 0, NULL, &sz, objs)) {
      for (UInt32 i = 0; i < sz / sizeof(AudioObjectID) && nReaders < 16; i++) {
        if (!isReader(objs[i])) continue;
        readers[nReaders++] = objs[i];
        int known = 0;
        for (int j = 0; j < nWatched; j++) if (watched[j] == objs[i]) known = 1;
        if (!known && nWatched < 128) {
          AudioObjectAddPropertyListener(objs[i], &ra, onChange, NULL);
          watched[nWatched++] = objs[i];
        }
      }
    }
  }
  for (int i = 0; i < nReaders; i++) {
    UInt32 on = 0, osz = sizeof on;
    if (!AudioObjectGetPropertyData(readers[i], &ra, 0, NULL, &osz, &on) && on) return 1;
  }
  return 0;
}

// Deliver HAL notifications on the HAL's own thread (no run loop here), and hear
// about processes coming and going.
void watchSystem(void) {
  AudioObjectPropertyAddress rl = addr(kAudioHardwarePropertyRunLoop, kAudioObjectPropertyScopeGlobal);
  CFRunLoopRef none = NULL;
  AudioObjectSetPropertyData(kAudioObjectSystemObject, &rl, 0, NULL, sizeof none, &none);
  AudioObjectPropertyAddress la = addr(kAudioHardwarePropertyProcessObjectList, kAudioObjectPropertyScopeGlobal);
  AudioObjectAddPropertyListener(kAudioObjectSystemObject, &la, onProcessList, NULL);
}

// Wraps the loopback in a public aggregate device. The app hides inputs that Chrome
// labels "(Virtual)", which BlackHole is; an aggregate of it is not. Returns the
// device, creating it once; 0 on failure.
unsigned int ensureAggregate(const char *uid, const char *name, const char *subUID) {
  unsigned int existing = deviceForUID(uid);
  if (existing) return existing;
  CFStringRef cuid = CFStringCreateWithCString(NULL, uid, kCFStringEncodingUTF8);
  CFStringRef cname = CFStringCreateWithCString(NULL, name, kCFStringEncodingUTF8);
  CFStringRef csub = CFStringCreateWithCString(NULL, subUID, kCFStringEncodingUTF8);
  const void *subKeys[] = {CFSTR(kAudioSubDeviceUIDKey)};
  const void *subVals[] = {csub};
  CFDictionaryRef sub = CFDictionaryCreate(NULL, subKeys, subVals, 1, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
  CFArrayRef subs = CFArrayCreate(NULL, (const void **)&sub, 1, &kCFTypeArrayCallBacks);
  int zero = 0;
  CFNumberRef no = CFNumberCreate(NULL, kCFNumberIntType, &zero);
  const void *keys[] = {CFSTR(kAudioAggregateDeviceUIDKey), CFSTR(kAudioAggregateDeviceNameKey),
                        CFSTR(kAudioAggregateDeviceSubDeviceListKey), CFSTR(kAudioAggregateDeviceMainSubDeviceKey),
                        CFSTR(kAudioAggregateDeviceIsPrivateKey), CFSTR(kAudioAggregateDeviceIsStackedKey)};
  const void *vals[] = {cuid, cname, subs, csub, no, no};
  CFDictionaryRef desc = CFDictionaryCreate(NULL, keys, vals, 6, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
  AudioObjectID dev = 0;
  OSStatus st = AudioHardwareCreateAggregateDevice(desc, &dev);
  CFRelease(desc); CFRelease(no); CFRelease(subs); CFRelease(sub); CFRelease(csub); CFRelease(cname); CFRelease(cuid);
  return st ? 0 : dev;
}

double skippedMs(void) { return rate ? atomic_load(&skipped) * 1000.0 / rate : 0; }
double spedMs(void) { return rate ? atomic_load(&sped) * 1000.0 / rate : 0; }
double floorDb(void) { return atomic_load(&noiseFloor); }

// SPDX-License-Identifier: BSD-2-Clause-Patent
// Meizu 21 Aicy Ring RGB LED driver (Awinic AW20072: I2C 0x3a on qupv3_hub_i2c7,
// TLMM SDA=GPIO78, SCL=GPIO79, RESET=GPIO100; 16 clockwise RGB LEDs = 48 channels).
// Stock Flyme charging logic + beat-reactive music rhythm + mBack pulse + manual effects.
extern "C" volatile int32_t meizu21_battery_stats[16];
extern "C" volatile uint32_t meizu21_audio_live_peak;
extern "C" volatile uint64_t meizu21_audio_live_ms;
extern "C" unsigned meizu21_screen_off(void);

static struct {
  uintptr_t pin[3];
  OSSharedPtr<IOMemoryMap> map[3];
  uint32_t orig[3], origIo[3], run[3];
  unsigned stage, err, chipId, nacks, frames, started;
  volatile unsigned mode;         /* 0=off 1=auto 2=solid 3=breath 4=rainbow 5=music 6=charge */
  volatile uint32_t color;        /* 0xRRGGBB (manual / fallback color) */
  volatile uint32_t musicColor;   /* 0xRRGGBB (album cover synced color for music mode) */
  volatile unsigned musicColorOn; /* 1=use musicColor with smooth crossfade during music */
  volatile unsigned bright;       /* 1..63 (AW20072 DIM range) */
  volatile unsigned speed;        /* 1..10 */
  volatile unsigned audioEn;      /* 1=music reactive in auto */
  volatile unsigned chargeEn;     /* 1=Flyme charging logic in auto */
  volatile unsigned chargeAlways; /* 0=Flyme default (play & fade out), 1=always show while charging */
  volatile unsigned mbackFlash;   /* 1=brief flash overlay on mBack press */
  volatile unsigned reinitReq;
  volatile unsigned demoChgReq;
  volatile uint64_t pulseUntilMs;
  volatile uint32_t lastPeak;
  volatile unsigned lastMusicLvl;
  volatile unsigned lastBatPct;
  volatile unsigned lastCharging;
  volatile unsigned activeKind;   /* 0=off 1=boot 2=music 3=charge 4=solid 5=breath 6=rainbow 7=pulse 8=unplug */
  bool hwOn;
  uint8_t prevDim[48];
  uint8_t prevFade[48];
  bool cacheValid;
} ar;

static int arWaitChannel;
static const unsigned arGpio[3] = {100, 78, 79};
enum { AR_RST = 0, AR_SDA = 1, AR_SCL = 2 };
#define AR_ADDR 0x3a

/* Exact clockwise 16-LED RGB channel offsets from Meizu 21 AW20072 layout */
static const uint8_t kArLedCh[16] = {
  0x1e, 0x21, 0x24, 0x27, 0x2a, 0x2d, 0x00, 0x03,
  0x06, 0x09, 0x0c, 0x0f, 0x12, 0x15, 0x18, 0x1b
};

/* 64-entry smooth sine-like curve (0..255) for integer-only breathing */
static const uint8_t kArSine64[64] = {
  128,140,152,165,176,188,198,208,218,226,234,240,245,250,253,255,
  255,255,253,250,245,240,234,226,218,208,198,188,176,165,152,140,
  128,115,103, 90, 79, 67, 57, 47, 37, 29, 21, 15, 10,  5,  2,  0,
    0,  0,  2,  5, 10, 15, 21, 29, 37, 47, 57, 67, 79, 90,103,115
};

static uint64_t arNowMs(void) {
  uint64_t ns = 0;
  absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
  return ns / 1000000ULL;
}
static uint32_t arRd(uintptr_t b, unsigned o) {
  uint32_t v = *(volatile uint32_t *)(b + o);
  __asm__ volatile("dmb oshld" ::: "memory");
  return v;
}
static void arWr(uintptr_t b, unsigned o, uint32_t v) {
  *(volatile uint32_t *)(b + o) = v;
  __asm__ volatile("dsb osh" ::: "memory");
}
static void arWait(unsigned ms) {
  uint64_t d;
  clock_interval_to_deadline(ms, NSEC_PER_MSEC, &d);
  (void)assert_wait_deadline(&arWaitChannel, THREAD_UNINT, d);
  thread_block(THREAD_CONTINUE_NULL);
}
static void arLow(unsigned i) {
  arWr(ar.pin[i], 4, arRd(ar.pin[i], 4) & ~2u);
  arWr(ar.pin[i], 0, ar.run[i] | (1u << 9));
}
static void arRelease(unsigned i) {
  arWr(ar.pin[i], 0, ar.run[i] & ~(1u << 9));
}
static unsigned arSample(unsigned i) { return arRd(ar.pin[i], 4) & 1u; }
static inline void arDelay(void) { IODelay(2); }
static void arSclHigh(void) {
  arRelease(AR_SCL);
  for (unsigned n = 0; n < 200 && !arSample(AR_SCL); n++) IODelay(1);
}
static void arStart(void) {
  arRelease(AR_SDA); arSclHigh(); arDelay();
  arLow(AR_SDA); arDelay(); arLow(AR_SCL); arDelay();
}
static void arStop(void) {
  arLow(AR_SDA); arDelay(); arSclHigh(); arDelay();
  arRelease(AR_SDA); arDelay();
}
static bool arByte(uint8_t b) {
  for (unsigned i = 0; i < 8; i++) {
    if (b & 0x80) arRelease(AR_SDA); else arLow(AR_SDA);
    b = (uint8_t)(b << 1);
    arDelay(); arSclHigh(); arDelay(); arLow(AR_SCL);
  }
  arRelease(AR_SDA); arDelay(); arSclHigh(); arDelay();
  bool ack = !arSample(AR_SDA);
  arLow(AR_SCL); arDelay();
  return ack;
}
static uint8_t arRecv(bool ack) {
  uint8_t v = 0;
  arRelease(AR_SDA);
  for (unsigned i = 0; i < 8; i++) {
    arDelay(); arSclHigh(); arDelay();
    v = (uint8_t)((v << 1) | arSample(AR_SDA));
    arLow(AR_SCL);
  }
  if (ack) arLow(AR_SDA); else arRelease(AR_SDA);
  arDelay(); arSclHigh(); arDelay(); arLow(AR_SCL); arRelease(AR_SDA);
  return v;
}
static int arW(uint8_t reg, uint8_t v) {
  arStart();
  if (!arByte((AR_ADDR << 1) | 0) || !arByte(reg) || !arByte(v)) {
    arStop(); ++ar.nacks; return -1;
  }
  arStop();
  return 0;
}
static int arR(uint8_t reg, uint8_t *v) {
  arStart();
  if (!arByte((AR_ADDR << 1) | 0) || !arByte(reg)) {
    arStop(); ++ar.nacks; return -1;
  }
  arStart();
  if (!arByte((AR_ADDR << 1) | 1)) {
    arStop(); ++ar.nacks; return -2;
  }
  *v = arRecv(false);
  arStop();
  return 0;
}

static int arSetupPins(void) {
  for (unsigned i = 0; i < 3; i++) {
    if (!ar.pin[i]) {
      ar.pin[i] = mapPhys(0xf100000ULL + (uint64_t)arGpio[i] * 0x1000ULL, 0x1000, ar.map[i]);
      if (!ar.pin[i]) return 1;
      ar.orig[i] = arRd(ar.pin[i], 0);
      ar.origIo[i] = arRd(ar.pin[i], 4);
      if (ar.orig[i] == 0xffffffffu || !gg_pin_owned(ar.orig[i])) return 2 + (int)i;
    }
  }
  ar.run[AR_RST] = (ar.orig[AR_RST] & ~0x3ffu) | (2u << 6) | (1u << 9);
  ar.run[AR_SDA] = (ar.orig[AR_SDA] & ~0x3ffu) | (2u << 6) | 3u;
  ar.run[AR_SCL] = (ar.orig[AR_SCL] & ~0x3ffu) | (2u << 6) | 3u;
  arWr(ar.pin[AR_RST], 4, arRd(ar.pin[AR_RST], 4) & ~2u);
  arWr(ar.pin[AR_RST], 0, ar.run[AR_RST]);
  arWait(2);
  arWr(ar.pin[AR_RST], 4, arRd(ar.pin[AR_RST], 4) | 2u);
  arWait(4);
  arRelease(AR_SDA);
  arRelease(AR_SCL);
  arWait(1);
  return 0;
}

static int arHwEnable(void) {
  if (arW(0xf0, 0xc0)) return -1;
  if (arW(0x02, 0x01)) return -2;
  arWait(2);
  if (arW(0x03, 0x58)) return -3;
  if (arW(0x80, 0x05)) return -4;
  if (arW(0x01, 0x00)) return -5;
  ar.hwOn = true;
  ar.cacheValid = false;
  return 0;
}

static int arHwOff(void) {
  if (arW(0xf0, 0xc0)) return -1;
  if (arW(0x02, 0x01)) return -2;
  arWait(2);
  if (arW(0x03, 0x00)) return -3;
  for (uint8_t r = 0x31; r <= 0x3c; r++) (void)arW(r, 0x00);
  if (arW(0x80, 0x05)) return -4;
  if (arW(0x01, 0x00)) return -5;
  ar.hwOn = false;
  ar.cacheValid = false;
  return 0;
}

static int arChipInit(void) {
  uint8_t id = 0;
  int e = -1;
  for (unsigned tries = 0; tries < 3; tries++) {
    if (arW(0xf0, 0xc0) == 0 && arR(0x00, &id) == 0 && id == 0x18) { e = 0; break; }
    arWait(5);
  }
  ar.chipId = id;
  if (e != 0) { ar.err = 900 + id; return -20; }
  if (arHwOff() != 0) { ar.err = 950; return -21; }
  return 0;
}

/* Integer HSV (h:0..359, s:0..255, v:0..255) -> RGB */
static void arHsvToRgb(unsigned h, unsigned s, unsigned v, uint8_t *r, uint8_t *g, uint8_t *b) {
  h %= 360u;
  unsigned region = h / 60u;
  unsigned rem = (h - region * 60u) * 255u / 60u;
  unsigned p = (v * (255u - s)) / 255u;
  unsigned q = (v * (255u - ((s * rem) / 255u))) / 255u;
  unsigned t = (v * (255u - ((s * (255u - rem)) / 255u))) / 255u;
  switch (region) {
    case 0: *r = (uint8_t)v; *g = (uint8_t)t; *b = (uint8_t)p; break;
    case 1: *r = (uint8_t)q; *g = (uint8_t)v; *b = (uint8_t)p; break;
    case 2: *r = (uint8_t)p; *g = (uint8_t)v; *b = (uint8_t)t; break;
    case 3: *r = (uint8_t)p; *g = (uint8_t)q; *b = (uint8_t)v; break;
    case 4: *r = (uint8_t)t; *g = (uint8_t)p; *b = (uint8_t)v; break;
    default:*r = (uint8_t)v; *g = (uint8_t)p; *b = (uint8_t)q; break;
  }
}

static void arCommitPixels(const uint8_t rgb[16][3], uint8_t dim) {
  if (!ar.hwOn) {
    if (arHwEnable() != 0) return;
  }
  /* Hardware white-balance from stock Meizu 21 aw20072_led_breath_white.bin (R:G:B = 0x0f:0x0a:0x08).
   * Without this calibration, G and B LEDs are ~1.5x-1.9x brighter than R, making white look cold blue
   * and green look teal. Pure R/G/B and warm/white tones match stock Flyme accurately with this scaling. */
  uint8_t dimR = dim;
  uint8_t dimG = (uint8_t)((unsigned)dim * 10u / 15u);
  uint8_t dimB = (uint8_t)((unsigned)dim * 8u / 15u);
  if (dim > 0) {
    if (dimG == 0) dimG = 1;
    if (dimB == 0) dimB = 1;
  }
  uint8_t nextDim[48], nextFade[48];
  for (unsigned i = 0; i < 48; i++) { nextDim[i] = 0; nextFade[i] = 0; }
  for (unsigned i = 0; i < 16; i++) {
    uint8_t ch = kArLedCh[i];
    nextDim[ch + 0] = rgb[i][0] ? dimR : 0;
    nextDim[ch + 1] = rgb[i][1] ? dimG : 0;
    nextDim[ch + 2] = rgb[i][2] ? dimB : 0;
    nextFade[ch + 0] = rgb[i][0];
    nextFade[ch + 1] = rgb[i][1];
    nextFade[ch + 2] = rgb[i][2];
  }
  bool anyDim = false, anyFade = false;
  for (unsigned i = 0; i < 48; i++) {
    if (!ar.cacheValid || nextDim[i] != ar.prevDim[i]) anyDim = true;
    if (!ar.cacheValid || nextFade[i] != ar.prevFade[i]) anyFade = true;
  }
  if (anyDim && arW(0xf0, 0xc1) == 0) {
    for (unsigned i = 0; i < 48; i++) {
      if (!ar.cacheValid || nextDim[i] != ar.prevDim[i]) {
        if (arW((uint8_t)i, nextDim[i]) == 0) ar.prevDim[i] = nextDim[i];
      }
    }
  }
  if (anyFade && arW(0xf0, 0xc2) == 0) {
    for (unsigned i = 0; i < 48; i++) {
      if (!ar.cacheValid || nextFade[i] != ar.prevFade[i]) {
        if (arW((uint8_t)i, nextFade[i]) == 0) ar.prevFade[i] = nextFade[i];
      }
    }
  }
  ar.cacheValid = true;
  ++ar.frames;
}

/*
 * Stock Flyme Meizu 21 Aicy Ring charging visual (matched to vendor.meizu.hardware.aw_light@1.0-service):
 * - Charged portion: pure stock green (R=0, G=255, B=0) with gentle breathing
 * - Remaining portion: soft calibrated pure white (255,255,255 scaled down, hardware balanced 15:10:8)
 */
static void arRenderFlymeChargeProgress(uint8_t rgb[16][3], unsigned pct, bool isFull,
                                        uint64_t nowMs, unsigned spd, unsigned fadeScale) {
  unsigned greenLeds = isFull ? 16u : ((pct * 16u + 50u) / 100u);
  if (!isFull && pct > 0 && greenLeds < 1u) greenLeds = 1u;
  if (greenLeds > 16u) greenLeds = 16u;

  unsigned phase = (unsigned)((nowMs * (uint64_t)(spd + 2)) / 105ULL) & 63u;
  unsigned gWave = isFull ? 255u : (145u + (unsigned)kArSine64[phase] * 110u / 255u);
  unsigned wLvl = 110u;

  for (unsigned i = 0; i < 16; i++) {
    unsigned r, g, b;
    if (i < greenLeds) {
      /* Pure stock Flyme charging green (zero red, zero blue) */
      r = 0u;
      g = gWave;
      b = 0u;
    } else {
      /* Soft pure white base (hardware calibrated to neutral white via 15:10:8 DIM) */
      r = wLvl;
      g = wLvl;
      b = wLvl;
    }
    rgb[i][0] = (uint8_t)((r * fadeScale) / 255u);
    rgb[i][1] = (uint8_t)((g * fadeScale) / 255u);
    rgb[i][2] = (uint8_t)((b * fadeScale) / 255u);
  }
}

/*
 * Stock Flyme plug-in animation:
 * 0..900ms: clockwise pure-green spin around the ring once
 * 900..4500ms: pure white base + pure green percentage progress arc
 * 4500..5500ms: smooth fade-out (unless chargeAlways==1)
 */
static bool arRenderFlymeChargeEvent(uint8_t rgb[16][3], uint64_t elapsedMs, unsigned pct,
                                     bool isFull, uint64_t nowMs, unsigned spd, bool alwaysOn) {
  if (elapsedMs < 900ULL) {
    unsigned head = (unsigned)((elapsedMs * 16ULL) / 900ULL);
    if (head > 15u) head = 15u;
    for (unsigned i = 0; i < 16; i++) {
      if (i == head) {
        rgb[i][0] = 0; rgb[i][1] = 255; rgb[i][2] = 0;
      } else if (i < head) {
        unsigned trail = (head - i <= 4u) ? (220u - (head - i) * 38u) : 65u;
        rgb[i][0] = 0;
        rgb[i][1] = (uint8_t)trail;
        rgb[i][2] = 0;
      } else {
        rgb[i][0] = 0; rgb[i][1] = 0; rgb[i][2] = 0;
      }
    }
    return true;
  }
  if (alwaysOn || elapsedMs < 4500ULL) {
    arRenderFlymeChargeProgress(rgb, pct, isFull, nowMs, spd, 255u);
    return true;
  }
  if (elapsedMs < 5500ULL) {
    unsigned scale = (unsigned)(((5500ULL - elapsedMs) * 255ULL) / 1000ULL);
    arRenderFlymeChargeProgress(rgb, pct, isFull, nowMs, spd, scale);
    return true;
  }
  return false;
}

static void arThread(void *, wait_result_t) {
  ar.stage = 1;
  int e = arSetupPins();
  if (e) { ar.err = (unsigned)e; ar.stage = 90; IOLog("MEIZU21 RING: pin setup failed err=%d\n", e); goto done; }
  ar.stage = 2;
  e = arChipInit();
  if (e) { ar.stage = 91; IOLog("MEIZU21 RING: AW20072 init failed err=%u id=0x%02x nacks=%u\n", ar.err, ar.chipId, ar.nacks); goto done; }
  ar.stage = 3;
  IOLog("MEIZU21 RING: AW20072 ready id=0x%02x (16 RGB LEDs on GPIO78/79, RST=GPIO100)\n", ar.chipId);

  {
    const uint64_t bootUntil = arNowMs() + 1200ULL;
    /* Adaptive dual-bound bass/RMS AGC + sweet-spot smooth punch + cover color crossfade */
    uint32_t agcMax = 0x400000u;
    uint32_t agcMin = 0x080000u;
    unsigned fastEnv = 0;
    unsigned beatAvg = 0;
    unsigned beatBoost = 0;
    unsigned lastLvl = 0;
    /* Smoothed RGB (fixed-point x256) for silky ~400ms crossfade when switching album covers */
    unsigned curMR = 0x00u << 8, curMG = 0xd4u << 8, curMB = 0xffu << 8;
    bool curMInit = false;

    /* Flyme charging transition tracking */
    bool batSeenValid = false;
    bool prevCharging = false;
    bool prevFull = false;
    uint64_t chargeAnimStartMs = 0;
    bool chargeAnimActive = false;
    uint64_t unplugAnimStartMs = 0;
    bool unplugAnimActive = false;
    unsigned unplugPct = 50u;

    for (;;) {
      if (__atomic_exchange_n(&ar.reinitReq, 0u, __ATOMIC_ACQ_REL)) {
        (void)arSetupPins();
        (void)arChipInit();
        ar.cacheValid = false;
      }

      const uint64_t now = arNowMs();
      const unsigned mode = __atomic_load_n(&ar.mode, __ATOMIC_ACQUIRE);
      const uint32_t color = __atomic_load_n(&ar.color, __ATOMIC_ACQUIRE);
      unsigned bright = __atomic_load_n(&ar.bright, __ATOMIC_ACQUIRE);
      if (bright > 63u) bright = 63u;
      unsigned spd = __atomic_load_n(&ar.speed, __ATOMIC_ACQUIRE);
      if (spd < 1u) spd = 1u;
      if (spd > 10u) spd = 10u;
      const unsigned audioEn = __atomic_load_n(&ar.audioEn, __ATOMIC_ACQUIRE);
      const unsigned chargeEn = __atomic_load_n(&ar.chargeEn, __ATOMIC_ACQUIRE);
      const unsigned chargeAlways = __atomic_load_n(&ar.chargeAlways, __ATOMIC_ACQUIRE);
      const unsigned mbackFlash = __atomic_load_n(&ar.mbackFlash, __ATOMIC_ACQUIRE);
      const uint64_t pulseUntil = __atomic_load_n(&ar.pulseUntilMs, __ATOMIC_ACQUIRE);
      const bool pulsing = (mbackFlash != 0 && now < pulseUntil);

      /* Sample battery state & detect plug / unplug / full transitions */
      const int32_t bState = __atomic_load_n(&meizu21_battery_stats[0], __ATOMIC_RELAXED);
      const int32_t bCap = __atomic_load_n(&meizu21_battery_stats[1], __ATOMIC_RELAXED);
      const int32_t bStat = __atomic_load_n(&meizu21_battery_stats[2], __ATOMIC_RELAXED);
      const int32_t bUsb = __atomic_load_n(&meizu21_battery_stats[3], __ATOMIC_RELAXED);
      const bool batValid = (bState == 4);
      unsigned batPct = batValid ? (unsigned)((bCap < 0 ? 0 : (bCap > 10000 ? 10000 : bCap)) / 100) : 50u;
      const bool isFull = batValid && (bStat == 4 || (bUsb != 0 && batPct >= 100));
      const bool isCharging = batValid && (bUsb != 0 || bStat == 1 || bStat == 4);
      ar.lastBatPct = batPct;
      ar.lastCharging = isCharging ? (isFull ? 2u : 1u) : 0u;

      if (__atomic_exchange_n(&ar.demoChgReq, 0u, __ATOMIC_ACQ_REL)) {
        chargeAnimStartMs = now;
        chargeAnimActive = true;
        unplugAnimActive = false;
      }

      if (batValid) {
        if (!batSeenValid) {
          batSeenValid = true;
          prevCharging = isCharging;
          prevFull = isFull;
          if (isCharging) {
            /* Plugged in at boot: trigger one Flyme charge cycle after boot sweep */
            chargeAnimStartMs = (now < bootUntil) ? bootUntil : now;
            chargeAnimActive = true;
          }
        } else {
          if (isCharging && !prevCharging) {
            /* Charger plugged in -> Flyme spin + white/green progress + fade */
            chargeAnimStartMs = now;
            chargeAnimActive = true;
            unplugAnimActive = false;
          } else if (!isCharging && prevCharging) {
            /* Charger unplugged -> smooth Flyme fade-out */
            unplugAnimStartMs = now;
            unplugAnimActive = true;
            unplugPct = batPct;
            chargeAnimActive = false;
          } else if (isCharging && isFull && !prevFull) {
            /* Just reached 100% -> show full green celebration then fade */
            chargeAnimStartMs = now;
            chargeAnimActive = true;
          }
          prevCharging = isCharging;
          prevFull = isFull;
        }
      }

      /* Sample live 120Hz bass-weighted + RMS audio energy & run punchy monochrome beat envelope */
      const uint64_t auMs = __atomic_load_n(&meizu21_audio_live_ms, __ATOMIC_RELAXED);
      const uint32_t auPk = __atomic_load_n(&meizu21_audio_live_peak, __ATOMIC_RELAXED);
      const bool auRecent = (auMs != 0 && now >= auMs && (now - auMs) < 450ULL && auPk > 0x8000u);
      ar.lastPeak = auRecent ? auPk : 0u;
      if (auRecent) {
        /* Sliding ceiling (fast rise, gentle decay) and sliding floor (hugs between-beat valley) */
        if (auPk > agcMax) agcMax = (agcMax * 2u + auPk) / 3u;
        else agcMax = (agcMax * 63u + auPk) / 64u;
        if (agcMax < 0x20000u) agcMax = 0x20000u;

        if (auPk < agcMin) agcMin = (agcMin * 2u + auPk) / 3u;
        else agcMin = (agcMin * 19u + auPk) / 20u;
        uint32_t maxFloor = (agcMax * 82u) / 100u;
        if (agcMin > maxFloor) agcMin = maxFloor;

        uint32_t span = agcMax - agcMin;
        if (span < (agcMax / 5u)) span = agcMax / 5u;
        if (span < 0x8000u) span = 0x8000u;

        unsigned norm = 0;
        if (auPk > agcMin) {
          uint64_t num = (uint64_t)(auPk - agcMin) * 255ULL;
          norm = (unsigned)(num / (uint64_t)span);
          if (norm > 255u) norm = 255u;
        }

        /* Sweet-spot beat detector (between v22 punch & v23 smooth):
         * clear beat contrast with silky rounded edges (no harsh strobe snap) */
        unsigned excess = (norm > beatAvg) ? (norm - beatAvg) : 0u;
        beatAvg = (beatAvg * 7u + norm) / 8u;
        unsigned target = (norm / 3u) + ((excess * 7u) / 2u);
        if (target > 255u) target = 255u;

        /* Crisp-yet-rounded attack (~30ms) + fluid decay (~165ms) */
        if (target > fastEnv) fastEnv = (fastEnv + target * 2u) / 3u;
        else fastEnv = (fastEnv * 3u + target) / 4u;

        /* 2.5-power perceptual gamma: deep dark-to-bright contrast without harsh cubic cliff */
        unsigned g2 = (fastEnv * fastEnv) / 255u;
        unsigned g25 = (g2 * (80u + (fastEnv * 175u) / 255u)) / 255u;
        if (g25 > 255u) g25 = 255u;
        beatBoost = g25;
      } else {
        fastEnv = (fastEnv * 3u) / 4u;
        beatAvg = (beatAvg * 3u) / 4u;
        beatBoost = (beatBoost * 3u) / 4u;
      }
      lastLvl = beatBoost;
      ar.lastMusicLvl = lastLvl;

      uint8_t rgb[16][3];
      for (unsigned i = 0; i < 16; i++) { rgb[i][0] = rgb[i][1] = rgb[i][2] = 0; }
      bool wantOn = false;
      unsigned waitMs = 40;
      unsigned kind = 0;

      if (now < bootUntil && mode != 0) {
        /* Boot rainbow sweep */
        unsigned baseHue = (unsigned)((now * 360ULL) / 900ULL);
        for (unsigned i = 0; i < 16; i++) {
          arHsvToRgb(baseHue + i * 22u, 255, 255, &rgb[i][0], &rgb[i][1], &rgb[i][2]);
        }
        wantOn = true; waitMs = 28; kind = 1;
      } else if (mode == 0) {
        wantOn = false; waitMs = 150; kind = 0;
      } else if (mode == 2) {
        /* Solid */
        uint8_t cr = (uint8_t)((color >> 16) & 0xff), cg = (uint8_t)((color >> 8) & 0xff), cb = (uint8_t)(color & 0xff);
        for (unsigned i = 0; i < 16; i++) { rgb[i][0] = cr; rgb[i][1] = cg; rgb[i][2] = cb; }
        wantOn = (bright > 0); waitMs = 120; kind = 4;
      } else if (mode == 3) {
        /* Breath */
        uint8_t cr = (uint8_t)((color >> 16) & 0xff), cg = (uint8_t)((color >> 8) & 0xff), cb = (uint8_t)(color & 0xff);
        unsigned phase = (unsigned)((now * (uint64_t)(spd + 2)) / 80ULL) & 63u;
        unsigned w = 16u + (unsigned)kArSine64[phase] * 239u / 255u;
        for (unsigned i = 0; i < 16; i++) {
          rgb[i][0] = (uint8_t)((unsigned)cr * w / 255u);
          rgb[i][1] = (uint8_t)((unsigned)cg * w / 255u);
          rgb[i][2] = (uint8_t)((unsigned)cb * w / 255u);
        }
        wantOn = (bright > 0); waitMs = 30; kind = 5;
      } else if (mode == 4) {
        /* Rainbow chase */
        unsigned baseHue = (unsigned)((now * (uint64_t)(spd + 1)) / 24ULL) % 360u;
        for (unsigned i = 0; i < 16; i++) {
          arHsvToRgb(baseHue + i * 22u, 255, 255, &rgb[i][0], &rgb[i][1], &rgb[i][2]);
        }
        wantOn = (bright > 0); waitMs = 30; kind = 6;
      } else if (mode == 5 || (mode == 1 && audioEn && (auRecent || beatBoost > 2u))) {
        /* Sweet-spot Monochrome Beat Rhythm + Smooth Album-Art Color Crossfade */
        const unsigned useArt = __atomic_load_n(&ar.musicColorOn, __ATOMIC_ACQUIRE);
        const uint32_t tgtCol = useArt ? __atomic_load_n(&ar.musicColor, __ATOMIC_ACQUIRE) : color;
        unsigned tr = (tgtCol >> 16) & 0xffu;
        unsigned tg = (tgtCol >> 8) & 0xffu;
        unsigned tb = tgtCol & 0xffu;
        if ((tr | tg | tb) == 0) { tr = 0x00u; tg = 0xd4u; tb = 0xffu; }
        if (!curMInit) {
          curMR = tr << 8; curMG = tg << 8; curMB = tb << 8; curMInit = true;
        } else {
          /* Silky ~400ms crossfade between songs */
          curMR = (curMR * 11u + (tr << 8)) / 12u;
          curMG = (curMG * 11u + (tg << 8)) / 12u;
          curMB = (curMB * 11u + (tb << 8)) / 12u;
        }
        uint8_t cr = (uint8_t)(curMR >> 8);
        uint8_t cg = (uint8_t)(curMG >> 8);
        uint8_t cb = (uint8_t)(curMB >> 8);
        unsigned lvl = beatBoost;
        /* Smooth ember floor (fade=20) up to 255; paired with DIM (bright/6 -> bright) = ~80:1 contrast */
        unsigned fadeLvl = 20u + (lvl * 235u) / 255u;
        if (fadeLvl > 255u) fadeLvl = 255u;
        uint8_t rr = (uint8_t)((unsigned)cr * fadeLvl / 255u);
        uint8_t gg = (uint8_t)((unsigned)cg * fadeLvl / 255u);
        uint8_t bb = (uint8_t)((unsigned)cb * fadeLvl / 255u);
        if ((rr | gg | bb) == 0) {
          if (cr >= cg && cr >= cb) rr = 1;
          else if (cg >= cr && cg >= cb) gg = 1;
          else bb = 1;
        }
        for (unsigned i = 0; i < 16; i++) {
          rgb[i][0] = rr;
          rgb[i][1] = gg;
          rgb[i][2] = bb;
        }
        wantOn = (bright > 0); waitMs = 20; kind = 2;
      } else if (mode == 6) {
        /* Force stock Flyme white-base + green-progress battery ring */
        arRenderFlymeChargeProgress(rgb, batPct, isFull, now, spd, 255u);
        wantOn = (bright > 0); waitMs = 35; kind = 3;
      } else if (mode == 1 && chargeEn && unplugAnimActive) {
        /* Stock Flyme unplug smooth fade-out (650ms) */
        if (now >= unplugAnimStartMs && (now - unplugAnimStartMs) < 650ULL) {
          unsigned scale = (unsigned)(((650ULL - (now - unplugAnimStartMs)) * 255ULL) / 650ULL);
          arRenderFlymeChargeProgress(rgb, unplugPct, false, now, spd, scale);
          wantOn = (bright > 0); waitMs = 28; kind = 8;
        } else {
          unplugAnimActive = false;
          wantOn = false; waitMs = 100; kind = 0;
        }
      } else if (mode == 1 && chargeEn && (chargeAnimActive || (isCharging && chargeAlways))) {
        /* Stock Flyme charging: spin -> white base + green progress -> auto fade (or stay if chargeAlways) */
        if (chargeAnimActive && now >= chargeAnimStartMs) {
          if (arRenderFlymeChargeEvent(rgb, now - chargeAnimStartMs, batPct, isFull, now, spd, chargeAlways != 0)) {
            wantOn = (bright > 0); waitMs = 28; kind = 3;
          } else {
            chargeAnimActive = false;
            wantOn = false; waitMs = 120; kind = 0;
          }
        } else if (isCharging && chargeAlways) {
          arRenderFlymeChargeProgress(rgb, batPct, isFull, now, spd, 255u);
          wantOn = (bright > 0); waitMs = 40; kind = 3;
        } else {
          wantOn = false; waitMs = 120; kind = 0;
        }
      } else {
        wantOn = false; waitMs = 120; kind = 0;
      }

      /* Overlay brief crisp flash on mBack press */
      if (pulsing && mode != 0 && bright > 0) {
        unsigned rem = (unsigned)(pulseUntil - now);
        unsigned pw = rem > 220u ? 255u : (rem * 255u / 220u);
        for (unsigned i = 0; i < 16; i++) {
          unsigned r = (unsigned)rgb[i][0] + (pw * 180u / 255u);
          unsigned g = (unsigned)rgb[i][1] + pw;
          unsigned b = (unsigned)rgb[i][2] + pw;
          rgb[i][0] = r > 255u ? 255u : (uint8_t)r;
          rgb[i][1] = g > 255u ? 255u : (uint8_t)g;
          rgb[i][2] = b > 255u ? 255u : (uint8_t)b;
        }
        wantOn = true; waitMs = 25;
        if (kind == 0) kind = 7;
      }

      ar.activeKind = kind;
      if (wantOn) {
        unsigned outDim = bright;
        if (kind == 2 && !pulsing) {
          /* Sweet-spot hardware current (DIM) modulation: bright/6 -> bright (~80:1 combined with FADE) */
          unsigned minDim = bright / 6u;
          if (minDim < 3u) minDim = 3u;
          if (minDim > bright) minDim = bright;
          outDim = minDim + ((bright - minDim) * beatBoost) / 255u;
          if (outDim < 1u) outDim = 1u;
          if (outDim > 63u) outDim = 63u;
        }
        arCommitPixels(rgb, (uint8_t)outDim);
      } else {
        if (ar.hwOn) (void)arHwOff();
      }
      arWait(waitMs);
    }
  }
done:
  thread_terminate(current_thread());
}

extern "C" void meizu21_ring_pulse(void) {
  if (ar.stage != 3) return;
  __atomic_store_n(&ar.pulseUntilMs, arNowMs() + 220ULL, __ATOMIC_RELEASE);
  thread_wakeup((event_t)&arWaitChannel);
}

static unsigned arParseU32(const char *s, unsigned base) {
  unsigned v = 0;
  while (*s == ' ') ++s;
  if (base == 16 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) s += 2;
  if (base == 16 && s[0] == '#') ++s;
  while (*s) {
    unsigned d = 99;
    if (*s >= '0' && *s <= '9') d = (unsigned)(*s - '0');
    else if (base == 16 && *s >= 'a' && *s <= 'f') d = (unsigned)(*s - 'a' + 10);
    else if (base == 16 && *s >= 'A' && *s <= 'F') d = (unsigned)(*s - 'A' + 10);
    else break;
    v = v * base + d;
    ++s;
  }
  return v;
}

extern "C" unsigned meizu21_ring_status(char *out, unsigned cap) {
  if (!out || !cap) return 0;
  static const char *const kModes[7] = {"off","auto","solid","breath","rainbow","music","charge"};
  static const char *const kKinds[9] = {"off","boot","music","charge","solid","breath","rainbow","pulse","unplug"};
  unsigned m = __atomic_load_n(&ar.mode, __ATOMIC_RELAXED);
  unsigned k = ar.activeKind;
  char mcBuf[12];
  if (__atomic_load_n(&ar.musicColorOn, __ATOMIC_RELAXED)) {
    snprintf(mcBuf, sizeof mcBuf, "%06x", (unsigned)__atomic_load_n(&ar.musicColor, __ATOMIC_RELAXED));
  } else {
    strlcpy(mcBuf, "off", sizeof mcBuf);
  }
  int n = snprintf(out, cap,
    "stage=%u err=%u id=0x%02x nacks=%u frames=%u hw=%u mode=%s active=%s color=%06x mcolor=%s bright=%u speed=%u audio=%u charge=%u chargealways=%u mbackflash=%u bat=%u chg=%u peak=%u lvl=%u",
    ar.stage, ar.err, ar.chipId, ar.nacks, ar.frames, ar.hwOn ? 1u : 0u,
    m < 7 ? kModes[m] : "?", k < 9 ? kKinds[k] : "?",
    (unsigned)__atomic_load_n(&ar.color, __ATOMIC_RELAXED),
    mcBuf,
    (unsigned)__atomic_load_n(&ar.bright, __ATOMIC_RELAXED),
    (unsigned)__atomic_load_n(&ar.speed, __ATOMIC_RELAXED),
    (unsigned)__atomic_load_n(&ar.audioEn, __ATOMIC_RELAXED),
    (unsigned)__atomic_load_n(&ar.chargeEn, __ATOMIC_RELAXED),
    (unsigned)__atomic_load_n(&ar.chargeAlways, __ATOMIC_RELAXED),
    (unsigned)__atomic_load_n(&ar.mbackFlash, __ATOMIC_RELAXED),
    (unsigned)ar.lastBatPct, (unsigned)ar.lastCharging, (unsigned)ar.lastPeak, (unsigned)ar.lastMusicLvl);
  if (n < 0) return 0;
  return (unsigned)n < cap ? (unsigned)n : cap - 1;
}

extern "C" unsigned meizu21_ring_cmd(const char *cmd, char *out, unsigned cap) {
  if (!cmd) return meizu21_ring_status(out, cap);
  while (*cmd == ' ') ++cmd;
  if (!*cmd || !strcmp(cmd, "status")) return meizu21_ring_status(out, cap);

  if (!strncmp(cmd, "mode ", 5)) {
    const char *a = cmd + 5; while (*a == ' ') ++a;
    if (!strcmp(a, "off") || !strcmp(a, "0")) __atomic_store_n(&ar.mode, 0u, __ATOMIC_RELEASE);
    else if (!strcmp(a, "auto") || !strcmp(a, "1")) __atomic_store_n(&ar.mode, 1u, __ATOMIC_RELEASE);
    else if (!strcmp(a, "solid") || !strcmp(a, "2")) __atomic_store_n(&ar.mode, 2u, __ATOMIC_RELEASE);
    else if (!strcmp(a, "breath") || !strcmp(a, "3")) __atomic_store_n(&ar.mode, 3u, __ATOMIC_RELEASE);
    else if (!strcmp(a, "rainbow") || !strcmp(a, "4")) __atomic_store_n(&ar.mode, 4u, __ATOMIC_RELEASE);
    else if (!strcmp(a, "music") || !strcmp(a, "5")) __atomic_store_n(&ar.mode, 5u, __ATOMIC_RELEASE);
    else if (!strcmp(a, "charge") || !strcmp(a, "6")) __atomic_store_n(&ar.mode, 6u, __ATOMIC_RELEASE);
  } else if (!strncmp(cmd, "color ", 6)) {
    __atomic_store_n(&ar.color, arParseU32(cmd + 6, 16) & 0xffffffu, __ATOMIC_RELEASE);
  } else if (!strncmp(cmd, "musiccolor ", 11)) {
    const char *a = cmd + 11; while (*a == ' ') ++a;
    if (!strcmp(a, "off") || !strcmp(a, "-")) {
      __atomic_store_n(&ar.musicColorOn, 0u, __ATOMIC_RELEASE);
    } else {
      __atomic_store_n(&ar.musicColor, arParseU32(a, 16) & 0xffffffu, __ATOMIC_RELEASE);
      __atomic_store_n(&ar.musicColorOn, 1u, __ATOMIC_RELEASE);
    }
  } else if (!strncmp(cmd, "bright ", 7)) {
    unsigned b = arParseU32(cmd + 7, 10); if (b > 63u) b = 63u;
    __atomic_store_n(&ar.bright, b, __ATOMIC_RELEASE);
  } else if (!strncmp(cmd, "speed ", 6)) {
    unsigned s = arParseU32(cmd + 6, 10); if (s < 1u) s = 1u; if (s > 10u) s = 10u;
    __atomic_store_n(&ar.speed, s, __ATOMIC_RELEASE);
  } else if (!strncmp(cmd, "audio ", 6)) {
    __atomic_store_n(&ar.audioEn, arParseU32(cmd + 6, 10) ? 1u : 0u, __ATOMIC_RELEASE);
  } else if (!strncmp(cmd, "charge ", 7)) {
    __atomic_store_n(&ar.chargeEn, arParseU32(cmd + 7, 10) ? 1u : 0u, __ATOMIC_RELEASE);
  } else if (!strncmp(cmd, "chargealways ", 13)) {
    __atomic_store_n(&ar.chargeAlways, arParseU32(cmd + 13, 10) ? 1u : 0u, __ATOMIC_RELEASE);
  } else if (!strncmp(cmd, "mbackflash ", 11)) {
    __atomic_store_n(&ar.mbackFlash, arParseU32(cmd + 11, 10) ? 1u : 0u, __ATOMIC_RELEASE);
  } else if (!strcmp(cmd, "democharge")) {
    __atomic_store_n(&ar.demoChgReq, 1u, __ATOMIC_RELEASE);
  } else if (!strcmp(cmd, "pulse")) {
    meizu21_ring_pulse();
  } else if (!strcmp(cmd, "off")) {
    __atomic_store_n(&ar.mode, 0u, __ATOMIC_RELEASE);
  } else if (!strcmp(cmd, "auto")) {
    __atomic_store_n(&ar.mode, 1u, __ATOMIC_RELEASE);
  } else if (!strcmp(cmd, "rainbow")) {
    __atomic_store_n(&ar.mode, 4u, __ATOMIC_RELEASE);
  } else if (!strcmp(cmd, "reinit")) {
    __atomic_store_n(&ar.reinitReq, 1u, __ATOMIC_RELEASE);
  }
  thread_wakeup((event_t)&arWaitChannel);
  return meizu21_ring_status(out, cap);
}

static void meizu21AicyRingStart(void) {
  int en = 1;
  PE_parse_boot_argn("meizu21_ring", &en, sizeof(en));
  if (en == 0 || __atomic_exchange_n(&ar.started, 1u, __ATOMIC_ACQ_REL)) return;
  ar.mode = 1u;          /* auto: Flyme charge logic + beat-reactive music rhythm */
  ar.color = 0x00d4ffu;  /* Flyme cyan */
  ar.bright = 42u;
  ar.speed = 5u;
  ar.audioEn = 1u;
  ar.chargeEn = 1u;
  ar.chargeAlways = 0u;  /* Flyme default: spin + white/green progress -> smooth fade-out */
  ar.mbackFlash = 1u;
  thread_t t = THREAD_NULL;
  if (kernel_thread_start(arThread, nullptr, &t) == KERN_SUCCESS) thread_deallocate(t);
}

// SPDX-License-Identifier: BSD-2-Clause-Patent
// Meizu 21 Hardware mBack pressure sensor driver (Chipsea CS_PRESS M68):
//   I2C 0x72 on qupv3_hub_i2c4 (TLMM SDA=GPIO72, SCL=GPIO73)
//   IRQ pin: TLMM GPIO66 (active-high press event in stock Flyme report_key)
//   Power: PM8550VS GPIO4 (SPMI PPID 0x38b = enable1v8_gpio) + BOB1 (vdd_2v8)
// Mapped to iOS physical Home button (sweet_hid_key(3, down) -> kHIDUsage_Csmr_Menu)
// with mEngine haptic feedback (meizu21_haptic_play):
//   single press -> Home, double press -> App Switcher, long press -> Siri, off-screen -> Wake.
extern "C" void sweet_hid_key(int key, int down);
extern "C" bool meizu21_spmi_read(unsigned ppid, unsigned reg, uint8_t *value);
extern "C" int meizu21_spmi_owner(unsigned ppid);
extern "C" int meizu21_spmi_write(unsigned ppid, unsigned reg, uint8_t value);
extern "C" int meizu21_rpmh_enable_only(const char *name, char *why, unsigned cap);
extern "C" volatile uint64_t meizu21_mback_touch_ms;
extern "C" volatile int32_t meizu21_mback_touch_x;
extern "C" volatile int32_t meizu21_mback_touch_y;
extern "C" volatile uint32_t meizu21_mback_touch_down;

static struct {
  uintptr_t pin[3];
  OSSharedPtr<IOMemoryMap> map[3];
  uint32_t orig[3], origIo[3], run[3];
  unsigned stage, err, nacks, started;
  uint16_t fwVer;
  uint8_t spmiInfo[8];
  int spmiOwner;
  int bobVoteErr;
  unsigned irqIdle;
  volatile unsigned irqPin;
  volatile unsigned lastReg20;
  volatile int32_t lastForce;
  volatile unsigned pressed;
  volatile unsigned presses;
  volatile unsigned blocked;
  /* Runtime tunable settings */
  volatile unsigned enabled;     /* 1=active */
  volatile unsigned detectMode;  /* 0=auto(irq+force) 1=irq-only 2=force-only */
  volatile unsigned touchGate;   /* 0=allow anywhere 1=require bottom screen touch when screen on */
  volatile unsigned hapMode;     /* 0=off 1=press-only 2=press+release */
  volatile int32_t swDownTh;     /* software force press threshold */
  volatile int32_t swUpTh;       /* software force release threshold */
  volatile uint16_t hwDownTh;    /* M68 chip hardware down threshold */
  volatile uint16_t hwUpTh;      /* M68 chip hardware up threshold */
  volatile unsigned hwThValid;
  /* Async requests from sysctl / USB */
  volatile unsigned reinitReq;
  volatile unsigned simReq;
  volatile unsigned hwThSetReq;
  volatile uint16_t hwThNewDown;
  volatile uint16_t hwThNewUp;
  volatile unsigned scanReq;
  uint32_t scanMask[4];          /* 128-bit I2C bus scan ACK bitmap */
} mb;

static int mbWaitChannel;
static const unsigned mbGpio[3] = {66, 72, 73};
enum { MB_IRQ = 0, MB_SDA = 1, MB_SCL = 2 };
#define MB_ADDR 0x72
#define MB_SPMI_EN1V8 0x38bu /* PM8550VS (SID 3) pinctrl@8800 GPIO4 */

static uint64_t mbNowMs(void) {
  uint64_t ns = 0;
  absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
  return ns / 1000000ULL;
}
static uint32_t mbRd(uintptr_t b, unsigned o) {
  uint32_t v = *(volatile uint32_t *)(b + o);
  __asm__ volatile("dmb oshld" ::: "memory");
  return v;
}
static void mbWr(uintptr_t b, unsigned o, uint32_t v) {
  *(volatile uint32_t *)(b + o) = v;
  __asm__ volatile("dsb osh" ::: "memory");
}
static void mbWait(unsigned ms) {
  uint64_t d;
  clock_interval_to_deadline(ms, NSEC_PER_MSEC, &d);
  (void)assert_wait_deadline(&mbWaitChannel, THREAD_UNINT, d);
  thread_block(THREAD_CONTINUE_NULL);
}
static void mbLow(unsigned i) {
  mbWr(mb.pin[i], 4, mbRd(mb.pin[i], 4) & ~2u);
  mbWr(mb.pin[i], 0, mb.run[i] | (1u << 9));
}
static void mbRelease(unsigned i) {
  mbWr(mb.pin[i], 0, mb.run[i] & ~(1u << 9));
}
static unsigned mbSample(unsigned i) { return mbRd(mb.pin[i], 4) & 1u; }
static inline void mbDelay(void) { IODelay(4); } /* ~100 kHz safe for MCU slave */
static void mbSclHigh(void) {
  mbRelease(MB_SCL);
  /* Support I2C clock stretching by CS_PRESS M68 MCU (up to 2ms) */
  for (unsigned n = 0; n < 2000 && !mbSample(MB_SCL); n++) IODelay(1);
}
static void mbStart(void) {
  mbRelease(MB_SDA); mbSclHigh(); mbDelay();
  mbLow(MB_SDA); mbDelay(); mbLow(MB_SCL); mbDelay();
}
static void mbStop(void) {
  mbLow(MB_SDA); mbDelay(); mbSclHigh(); mbDelay();
  mbRelease(MB_SDA); mbDelay();
}
static bool mbByte(uint8_t b) {
  for (unsigned i = 0; i < 8; i++) {
    if (b & 0x80) mbRelease(MB_SDA); else mbLow(MB_SDA);
    b = (uint8_t)(b << 1);
    mbDelay(); mbSclHigh(); mbDelay(); mbLow(MB_SCL);
  }
  mbRelease(MB_SDA); mbDelay(); mbSclHigh(); mbDelay();
  bool ack = !mbSample(MB_SDA);
  mbLow(MB_SCL); mbDelay();
  return ack;
}
static uint8_t mbRecv(bool ack) {
  uint8_t v = 0;
  mbRelease(MB_SDA);
  for (unsigned i = 0; i < 8; i++) {
    mbDelay(); mbSclHigh(); mbDelay();
    v = (uint8_t)((v << 1) | mbSample(MB_SDA));
    mbLow(MB_SCL);
  }
  if (ack) mbLow(MB_SDA); else mbRelease(MB_SDA);
  mbDelay(); mbSclHigh(); mbDelay(); mbLow(MB_SCL); mbRelease(MB_SDA);
  return v;
}

static int mbWriteRaw(uint8_t reg, const uint8_t *d, unsigned n) {
  for (unsigned tries = 0; tries < 3; tries++) {
    mbStart();
    bool ok = mbByte((MB_ADDR << 1) | 0) && mbByte(reg);
    for (unsigned i = 0; ok && i < n; i++) ok = mbByte(d[i]);
    mbStop();
    if (ok) return 0;
    ++mb.nacks;
    mbWait(4);
  }
  return -1;
}
static int mbW1(uint8_t reg, uint8_t v) { return mbWriteRaw(reg, &v, 1); }
static int mbReadRaw(uint8_t reg, uint8_t *d, unsigned n) {
  for (unsigned tries = 0; tries < 3; tries++) {
    mbStart();
    if (!mbByte((MB_ADDR << 1) | 0) || !mbByte(reg)) {
      mbStop(); ++mb.nacks; mbWait(4); continue;
    }
    mbStart();
    if (!mbByte((MB_ADDR << 1) | 1)) {
      mbStop(); ++mb.nacks; mbWait(4); continue;
    }
    for (unsigned i = 0; i < n; i++) d[i] = mbRecv(i + 1 < n);
    mbStop();
    return 0;
  }
  return -1;
}
static void mbScanBus(void) {
  for (unsigned k = 0; k < 4; k++) mb.scanMask[k] = 0;
  for (unsigned a = 0x08; a <= 0x77; a++) {
    mbStart();
    bool ack = mbByte((uint8_t)((a << 1) | 0));
    mbStop();
    if (ack) mb.scanMask[a >> 5] |= (1u << (a & 31));
    IODelay(30);
  }
}

static void mbPowerEnable(bool tryBob) {
  static const uint8_t regs[7] = {0x04, 0x05, 0x40, 0x41, 0x42, 0x44, 0x46};
  bool rd = true;
  for (unsigned i = 0; i < 7; i++) {
    mb.spmiInfo[i] = 0;
    if (!meizu21_spmi_read(MB_SPMI_EN1V8, regs[i], &mb.spmiInfo[i])) rd = false;
  }
  mb.spmiInfo[7] = rd ? 1u : 0u;
  mb.spmiOwner = meizu21_spmi_owner(MB_SPMI_EN1V8);
  const bool alreadyHigh = rd && (mb.spmiInfo[6] & 0x80u) && ((mb.spmiInfo[2] & 3u) == 1u) && (mb.spmiInfo[5] & 0x80u);
  IOLog("MEIZU21 MBACK: PM8550VS GPIO4 (0x38b) rd=%u type=%02x sub=%02x mode=%02x vin=%02x pull=%02x src=%02x en=%02x owner=%d%s\n",
        rd ? 1u : 0u, mb.spmiInfo[0], mb.spmiInfo[1], mb.spmiInfo[2], mb.spmiInfo[3],
        mb.spmiInfo[4], mb.spmiInfo[5], mb.spmiInfo[6], mb.spmiOwner, alreadyHigh ? " (already HIGH)" : "");
  if (rd && !alreadyHigh && mb.spmiOwner == 0 && mb.spmiInfo[1] >= 0x10 && mb.spmiInfo[1] <= 0x13) {
    int e = meizu21_spmi_write(MB_SPMI_EN1V8, 0x42, 5);    /* no pull */
    if (!e) e = meizu21_spmi_write(MB_SPMI_EN1V8, 0x44, 0x80); /* output HIGH (invert bit7=1, src=0) */
    if (!e) e = meizu21_spmi_write(MB_SPMI_EN1V8, 0x40, 1);    /* digital output */
    if (!e) e = meizu21_spmi_write(MB_SPMI_EN1V8, 0x46, 0x80); /* enable */
    IOLog("MEIZU21 MBACK: PM8550VS GPIO4 enable write=%d\n", e);
    mbWait(25);
  }
  if (tryBob) {
    char why[64] = {0};
    mb.bobVoteErr = meizu21_rpmh_enable_only("bobb1", why, sizeof(why));
    IOLog("MEIZU21 MBACK: RPMh bobb1 enable-only=%d (%s)\n", mb.bobVoteErr, why);
    mbWait(30);
  }
}

static int mbSetupPins(void) {
  for (unsigned i = 0; i < 3; i++) {
    if (!mb.pin[i]) {
      mb.pin[i] = mapPhys(0xf100000ULL + (uint64_t)mbGpio[i] * 0x1000ULL, 0x1000, mb.map[i]);
      if (!mb.pin[i]) return 1;
      mb.orig[i] = mbRd(mb.pin[i], 0);
      mb.origIo[i] = mbRd(mb.pin[i], 4);
      if (mb.orig[i] == 0xffffffffu || !gg_pin_owned(mb.orig[i])) return 2 + (int)i;
    }
  }
  /* GPIO66 as input with pull-up (matches DT m68_irq), never drive output */
  mb.run[MB_IRQ] = (mb.orig[MB_IRQ] & ~0x3ffu) | 3u;
  mb.run[MB_SDA] = (mb.orig[MB_SDA] & ~0x3ffu) | (2u << 6) | 3u;
  mb.run[MB_SCL] = (mb.orig[MB_SCL] & ~0x3ffu) | (2u << 6) | 3u;
  mbWr(mb.pin[MB_IRQ], 0, mb.run[MB_IRQ]);
  mbRelease(MB_SDA);
  mbRelease(MB_SCL);
  mbWait(2);
  return 0;
}

static void mbWakeChip(void) {
  uint8_t dummy = 0;
  (void)mbReadRaw(0x02, &dummy, 1);
}

static int mbGetHwThreshold(uint8_t mode, uint16_t *downOut, uint16_t *upOut) {
  uint8_t z = 0, cmd = 0x33, arg[2] = {mode, 0}, len = 2, resp[5] = {0};
  mbWakeChip();
  if (mbW1(0x80, z) || mbW1(0x80, cmd) || mbWriteRaw(0x82, arg, 2) || mbW1(0x81, len)) return -1;
  mbWait(30);
  if (mbReadRaw(0x81, resp, 5)) return -2;
  if (resp[0] != 4) return -3;
  *downOut = (uint16_t)(resp[1] | ((uint16_t)resp[2] << 8));
  *upOut   = (uint16_t)(resp[3] | ((uint16_t)resp[4] << 8));
  return 0;
}

static int mbSetHwThreshold(uint8_t mode, uint16_t downTh, uint16_t upTh) {
  uint8_t buf[7];
  buf[0] = mode;
  buf[1] = 0;
  buf[2] = (uint8_t)(downTh & 0xff);
  buf[3] = (uint8_t)(downTh >> 8);
  buf[4] = (uint8_t)(upTh & 0xff);
  buf[5] = (uint8_t)(upTh >> 8);
  buf[6] = (uint8_t)((buf[0] + buf[2] + buf[3] + buf[4] + buf[5]) & 0xff);
  mbWakeChip();
  if (mbW1(0x80, 0x00) || mbW1(0x80, 0x32) || mbWriteRaw(0x82, buf, 7) || mbW1(0x81, 0x07)) return -1;
  mbWait(20);
  return 0;
}

static int mbReadPressure(uint8_t *reg20Out, int32_t *forceOut) {
  uint8_t st = 0;
  mbWakeChip();
  if (mbReadRaw(0x20, &st, 1) != 0) return -1;
  *reg20Out = st;
  if (st == 1) {
    uint8_t b[3] = {0};
    if (mbReadRaw(0x21, b, 3) == 0 && (uint8_t)((b[0] + b[1]) & 0xff) == b[2]) {
      *forceOut = (int16_t)((uint16_t)b[0] | ((uint16_t)b[1] << 8));
      return 1;
    }
  }
  return 0;
}

static int mbChipInit(void) {
  mbPowerEnable(false);
  uint8_t ver[2] = {0, 0};
  mbWakeChip();
  int e = mbReadRaw(0x05, ver, 2);
  if (e != 0) {
    /* Try enabling BOB1 if 0x72 NACKed */
    mbPowerEnable(true);
    mbWakeChip();
    e = mbReadRaw(0x05, ver, 2);
  }
  if (e != 0) {
    mbScanBus();
    mb.err = 910;
    return -20;
  }
  mb.fwVer = (uint16_t)(((uint16_t)ver[1] << 8) | ver[0]);
  /* Ensure chip is awake (reg 0x07 = 0) and interrupt mode enabled (reg 0x1e = 1) */
  (void)mbW1(0x07, 0x00);
  mbWait(10);
  (void)mbW1(0x1e, 0x01);
  mbWait(10);
  uint16_t dth = 0, uth = 0;
  if (mbGetHwThreshold(0, &dth, &uth) == 0) {
    mb.hwDownTh = dth;
    mb.hwUpTh = uth;
    mb.hwThValid = 1;
  }
  /* Record idle state of GPIO66 so a pulled-high pin can never stick Home down */
  mb.irqIdle = mbSample(MB_IRQ);
  mb.irqPin = mb.irqIdle;
  return 0;
}

static bool mbTouchAllowsPress(uint64_t nowMs) {
  if (!__atomic_load_n(&mb.touchGate, __ATOMIC_ACQUIRE)) return true;
  if (meizu21_screen_off()) return true; /* Always allow wake press while screen is dark */
  const uint32_t down = __atomic_load_n(&meizu21_mback_touch_down, __ATOMIC_RELAXED);
  const int32_t ty = __atomic_load_n(&meizu21_mback_touch_y, __ATOMIC_RELAXED);
  const uint64_t tms = __atomic_load_n(&meizu21_mback_touch_ms, __ATOMIC_RELAXED);
  /* Bottom ~21% of 2340px panel = y >= 1850 */
  if (ty >= 1850 && (down != 0 || (tms != 0 && nowMs >= tms && (nowMs - tms) < 400ULL))) return true;
  return false;
}

static void mbSetHomeState(bool down) {
  const bool was = (mb.pressed != 0);
  if (down == was) return;
  mb.pressed = down ? 1u : 0u;
  const unsigned hm = __atomic_load_n(&mb.hapMode, __ATOMIC_ACQUIRE);
  if (down) {
    ++mb.presses;
    if (hm >= 1) meizu21_haptic_play(0);
    sweet_hid_key(3, 1); /* kHIDUsage_Csmr_Menu (Home) DOWN */
    meizu21_ring_pulse();
  } else {
    sweet_hid_key(3, 0); /* kHIDUsage_Csmr_Menu (Home) UP */
    if (hm >= 2) meizu21_haptic_request(13); /* subtle 30% release click like Taptic Home */
  }
}

static void mbThread(void *, wait_result_t) {
  mb.stage = 1;
  int e = mbSetupPins();
  if (e) { mb.err = (unsigned)e; mb.stage = 90; IOLog("MEIZU21 MBACK: pin setup failed err=%d\n", e); goto done; }
  mb.stage = 2;
  e = mbChipInit();
  if (e) {
    mb.stage = 91;
    IOLog("MEIZU21 MBACK: CS_PRESS M68 init failed err=%u nacks=%u scan=%08x:%08x:%08x:%08x\n",
          mb.err, mb.nacks, mb.scanMask[0], mb.scanMask[1], mb.scanMask[2], mb.scanMask[3]);
    /* Keep thread alive so user can trigger reinit/scan/sim via serial or 8088 */
  } else {
    mb.stage = 3;
    IOLog("MEIZU21 MBACK: CS_PRESS M68 ready fw=0x%04x irqIdle=%u hwTh=%u/%u (valid=%u)\n",
          mb.fwVer, mb.irqIdle, mb.hwDownTh, mb.hwUpTh, mb.hwThValid);
  }

  {
    uint64_t downSinceMs = 0;
    unsigned pollDiv = 0;
    for (;;) {
      if (__atomic_exchange_n(&mb.reinitReq, 0u, __ATOMIC_ACQ_REL)) {
        mbSetHomeState(false);
        (void)mbSetupPins();
        if (mbChipInit() == 0) {
          mb.stage = 3;
          IOLog("MEIZU21 MBACK: reinit ok fw=0x%04x irqIdle=%u hwTh=%u/%u\n",
                mb.fwVer, mb.irqIdle, mb.hwDownTh, mb.hwUpTh);
        } else {
          mb.stage = 91;
        }
      }
      if (__atomic_exchange_n(&mb.scanReq, 0u, __ATOMIC_ACQ_REL)) {
        mbScanBus();
      }
      if (__atomic_exchange_n(&mb.simReq, 0u, __ATOMIC_ACQ_REL)) {
        mbSetHomeState(true);
        mbWait(90);
        mbSetHomeState(false);
      }
      if (__atomic_exchange_n(&mb.hwThSetReq, 0u, __ATOMIC_ACQ_REL) && mb.stage == 3) {
        uint16_t nd = __atomic_load_n(&mb.hwThNewDown, __ATOMIC_ACQUIRE);
        uint16_t nu = __atomic_load_n(&mb.hwThNewUp, __ATOMIC_ACQUIRE);
        if (mbSetHwThreshold(0, nd, nu) == 0) {
          uint16_t rd = 0, ru = 0;
          if (mbGetHwThreshold(0, &rd, &ru) == 0) {
            mb.hwDownTh = rd; mb.hwUpTh = ru; mb.hwThValid = 1;
          } else {
            mb.hwDownTh = nd; mb.hwUpTh = nu;
          }
          IOLog("MEIZU21 MBACK: hw threshold updated -> %u/%u\n", mb.hwDownTh, mb.hwUpTh);
        }
      }

      if (mb.stage != 3) {
        mbWait(100);
        continue;
      }

      const uint64_t now = mbNowMs();
      const unsigned en = __atomic_load_n(&mb.enabled, __ATOMIC_ACQUIRE);
      if (!en) {
        mbSetHomeState(false);
        mbWait(80);
        continue;
      }

      const unsigned mode = __atomic_load_n(&mb.detectMode, __ATOMIC_ACQUIRE);
      const unsigned pinNow = mbSample(MB_IRQ);
      mb.irqPin = pinNow;
      bool wantDown = (mb.pressed != 0);

      if (mode == 0 || mode == 1) {
        /* Fast zero-latency hardware IRQ pin path (matches stock report_key) */
        const bool irqActive = (mb.irqIdle == 0) ? (pinNow != 0) : (pinNow == 0);
        if (irqActive != wantDown) {
          wantDown = irqActive;
          /* Sample I2C reg 0x20/0x21 on edge for live diagnostics */
          uint8_t r20 = 0; int32_t f = mb.lastForce;
          if (mbReadPressure(&r20, &f) >= 0) { mb.lastReg20 = r20; mb.lastForce = f; }
        }
      }
      if (mode == 2 || (mode == 0 && (++pollDiv % 25u) == 0u)) {
        /* Periodic or pure-force I2C polling */
        uint8_t r20 = 0; int32_t f = 0;
        int pr = mbReadPressure(&r20, &f);
        if (pr >= 0) {
          mb.lastReg20 = r20;
          if (pr == 1) mb.lastForce = f;
          else if (r20 == 0) mb.lastForce = 0;
          if (mode == 2) {
            const int32_t dth = __atomic_load_n(&mb.swDownTh, __ATOMIC_ACQUIRE);
            const int32_t uth = __atomic_load_n(&mb.swUpTh, __ATOMIC_ACQUIRE);
            if (!wantDown && pr == 1 && f >= dth) wantDown = true;
            else if (wantDown && (r20 == 0 || (pr == 1 && f <= uth))) wantDown = false;
          }
        }
      }

      /* Apply touch gate only on rising edge (never block a release!) */
      if (wantDown && !mb.pressed) {
        if (!mbTouchAllowsPress(now)) {
          ++mb.blocked;
          wantDown = false;
        } else {
          downSinceMs = now;
        }
      }

      /* Safety: auto-release if held > 8 seconds */
      if (wantDown && mb.pressed && downSinceMs != 0 && now > downSinceMs + 8000ULL) {
        wantDown = false;
      }

      mbSetHomeState(wantDown);
      mbWait(meizu21_screen_off() ? 25u : 10u);
    }
  }
done:
  thread_terminate(current_thread());
}

extern "C" unsigned meizu21_mback_status(char *out, unsigned cap) {
  if (!out || !cap) return 0;
  static const char *const kModes[3] = {"auto", "irq", "force"};
  unsigned m = __atomic_load_n(&mb.detectMode, __ATOMIC_RELAXED);
  int n = snprintf(out, cap,
    "stage=%u err=%u fw=0x%04x nacks=%u en=%u mode=%s gate=%u hap=%u irq=%u idle=%u reg20=%u force=%d pressed=%u presses=%u blocked=%u hwth=%u/%u swth=%d/%d spmi=%02x/%02x/%02x/own%d scan=%08x:%08x:%08x:%08x",
    mb.stage, mb.err, (unsigned)mb.fwVer, mb.nacks,
    (unsigned)__atomic_load_n(&mb.enabled, __ATOMIC_RELAXED),
    m < 3 ? kModes[m] : "?",
    (unsigned)__atomic_load_n(&mb.touchGate, __ATOMIC_RELAXED),
    (unsigned)__atomic_load_n(&mb.hapMode, __ATOMIC_RELAXED),
    (unsigned)mb.irqPin, mb.irqIdle, (unsigned)mb.lastReg20, (int)mb.lastForce,
    (unsigned)mb.pressed, (unsigned)mb.presses, (unsigned)mb.blocked,
    (unsigned)mb.hwDownTh, (unsigned)mb.hwUpTh,
    (int)__atomic_load_n(&mb.swDownTh, __ATOMIC_RELAXED),
    (int)__atomic_load_n(&mb.swUpTh, __ATOMIC_RELAXED),
    mb.spmiInfo[2], mb.spmiInfo[5], mb.spmiInfo[6], mb.spmiOwner,
    mb.scanMask[0], mb.scanMask[1], mb.scanMask[2], mb.scanMask[3]);
  if (n < 0) return 0;
  return (unsigned)n < cap ? (unsigned)n : cap - 1;
}

static int mbParseInt(const char *s, const char **endOut) {
  while (*s == ' ') ++s;
  int sign = 1;
  if (*s == '-') { sign = -1; ++s; }
  int v = 0;
  while (*s >= '0' && *s <= '9') { v = v * 10 + (*s - '0'); ++s; }
  if (endOut) *endOut = s;
  return sign * v;
}

extern "C" unsigned meizu21_mback_cmd(const char *cmd, char *out, unsigned cap) {
  if (!cmd) return meizu21_mback_status(out, cap);
  while (*cmd == ' ') ++cmd;
  if (!*cmd || !strcmp(cmd, "status")) return meizu21_mback_status(out, cap);

  if (!strncmp(cmd, "en ", 3)) {
    __atomic_store_n(&mb.enabled, mbParseInt(cmd + 3, nullptr) ? 1u : 0u, __ATOMIC_RELEASE);
  } else if (!strncmp(cmd, "mode ", 5)) {
    const char *a = cmd + 5; while (*a == ' ') ++a;
    if (!strcmp(a, "auto") || !strcmp(a, "0")) __atomic_store_n(&mb.detectMode, 0u, __ATOMIC_RELEASE);
    else if (!strcmp(a, "irq") || !strcmp(a, "1")) __atomic_store_n(&mb.detectMode, 1u, __ATOMIC_RELEASE);
    else if (!strcmp(a, "force") || !strcmp(a, "2")) __atomic_store_n(&mb.detectMode, 2u, __ATOMIC_RELEASE);
  } else if (!strncmp(cmd, "gate ", 5)) {
    __atomic_store_n(&mb.touchGate, mbParseInt(cmd + 5, nullptr) ? 1u : 0u, __ATOMIC_RELEASE);
  } else if (!strncmp(cmd, "hap ", 4)) {
    int h = mbParseInt(cmd + 4, nullptr); if (h < 0) h = 0; if (h > 2) h = 2;
    __atomic_store_n(&mb.hapMode, (unsigned)h, __ATOMIC_RELEASE);
  } else if (!strncmp(cmd, "th ", 3)) {
    const char *p = cmd + 3;
    int d = mbParseInt(p, &p);
    int u = mbParseInt(p, &p);
    if (d > 0) {
      if (u <= 0 || u >= d) u = d * 7 / 10;
      __atomic_store_n(&mb.swDownTh, d, __ATOMIC_RELEASE);
      __atomic_store_n(&mb.swUpTh, u, __ATOMIC_RELEASE);
    }
  } else if (!strncmp(cmd, "hwth ", 5)) {
    const char *p = cmd + 5;
    int d = mbParseInt(p, &p);
    int u = mbParseInt(p, &p);
    if (d >= 20 && d <= 2000) {
      if (u <= 0 || u >= d) u = d * 7 / 10;
      __atomic_store_n(&mb.hwThNewDown, (uint16_t)d, __ATOMIC_RELEASE);
      __atomic_store_n(&mb.hwThNewUp, (uint16_t)u, __ATOMIC_RELEASE);
      __atomic_store_n(&mb.hwThSetReq, 1u, __ATOMIC_RELEASE);
    }
  } else if (!strcmp(cmd, "sim")) {
    __atomic_store_n(&mb.simReq, 1u, __ATOMIC_RELEASE);
  } else if (!strcmp(cmd, "scan")) {
    __atomic_store_n(&mb.scanReq, 1u, __ATOMIC_RELEASE);
  } else if (!strcmp(cmd, "reinit")) {
    __atomic_store_n(&mb.reinitReq, 1u, __ATOMIC_RELEASE);
  }
  thread_wakeup((event_t)&mbWaitChannel);
  return meizu21_mback_status(out, cap);
}

static void meizu21MBackStart(void) {
  int en = 1;
  PE_parse_boot_argn("meizu21_mback", &en, sizeof(en));
  if (en == 0 || __atomic_exchange_n(&mb.started, 1u, __ATOMIC_ACQ_REL)) return;
  mb.enabled = 1u;
  mb.detectMode = 0u; /* auto: hardware IRQ pin + periodic force sample */
  mb.touchGate = 0u;  /* off by default for easy bringup & screen-off wake */
  mb.hapMode = 2u;    /* press + subtle release click like iPhone 7/8 Taptic Home */
  mb.swDownTh = 120;
  mb.swUpTh = 70;
  thread_t t = THREAD_NULL;
  if (kernel_thread_start(mbThread, nullptr, &t) == KERN_SUCCESS) thread_deallocate(t);
}

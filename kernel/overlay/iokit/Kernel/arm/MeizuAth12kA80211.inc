/* D200: the Apple80211 layer for the Wi-Fi daemon (wifid): the ioctl requests on en0, the framework events and the join/scan glue. Adapted from
 * UniXNU-sheng WifiNet.cpp (BSD-2-Clause-Patent), "legacy" association layout. Included by MeizuAth12kNet.inc. */
#include <kern/thread_call.h>
#include <kern/clock.h>
#define SHENG_NS_BEGIN
#define SIOCSA80211 0x802869c8UL   // _IOW('i', 200, struct apple80211req)
#define SIOCGA80211 0xc02869c9UL   // _IOWR('i', 201, struct apple80211req)

struct apple80211req {
  char req_if_name[16];
  int32_t req_type;
  int32_t req_val;
  uint32_t req_len;
  uint32_t req_kernel;   // the layout's padding: nonzero when req_data is a kernel buffer (a user client's request); an ioctl clears it
  user_addr_t req_data;
};
static_assert(sizeof(apple80211req) == 40 && __builtin_offsetof(apple80211req, req_data) == 32, "request layout");

// request types
enum {
  kSsid = 1, kAuthType = 2, kCipherKey = 3, kChannel = 4, kPowerSave = 5, kTxPower = 7, kRate = 8, kBssid = 9, kScanReq = 10, kScanResult = 11,
  kCardCaps = 12, kState = 13, kPhyMode = 14, kOpMode = 15, kRssi = 16, kNoise = 17, kPower = 19, kAssociate = 20, kAssociateResult = 21,
  kDisassociate = 22, kSupportedChannels = 27, kLocale = 28, kDeauth = 29, kDriverVersion = 43, kHardwareVersion = 44, kCountryCode = 51,
  kRadioInfo = 54, kScanReqMultiple = 86, kScanCacheClear = 90, kCurrentNetwork = 103, kChannelsInfo = 207, kHwSupportedChannels = 254,
  kAbortScan = 382,
};
// The scan request's type field (offset 0x34): 3 asks for the results already held; the framework reads them at once, without waiting
// for the scan-done event.
enum { kScanTypeCached = 3 };
// events
enum { kEvPowerChanged = 1, kEvSsidChanged = 2, kEvBssidChanged = 3, kEvLinkChanged = 4, kEvAssocDone = 9, kEvScanDone = 10 };
// results of an association, as the framework numbers them
enum { kAssocPending = 0, kAssocOk = 1, kAssocFailed = 2, kAssocTimeout = 9, kAssocBadKey = 21 };

// 24A446 _dispatchAsyncAssocEvent reads ten 52-byte AP records followed by
// result at 0x214 and its validity flag at 0x218. An empty event is unsafe.
struct assoc_event27 {
  uint8_t attempts[10][52];
  uint32_t reserved[2], reason, result, has_result;
};
static_assert(sizeof(assoc_event27) == 540 && __builtin_offsetof(assoc_event27, result) == 0x214 &&
              __builtin_offsetof(assoc_event27, has_result) == 0x218, "24A446 association event");

struct channel { uint32_t version, channel, flags; };
struct channels_list { uint32_t version, count; channel list[401]; uint32_t unused; };           // 4824 bytes
struct scan_result {                                                                              // 1164 bytes
  uint32_t version; channel ch; uint16_t noise_known; int16_t noise, snr, rssi; uint16_t beacon_interval, capability; uint8_t bssid[6];
  uint8_t rate_count, unused0; uint32_t rates[15]; uint8_t ssid_length, ssid[32], unused1[3]; uint32_t age_ms; uint8_t flags, unused2;
  uint16_t elements_length; uint8_t elements[1024];
};
struct assoc_parameters {
  uint32_t ssid_length; uint8_t ssid[32]; uint8_t bssid[6], unused[2];
  uint32_t key_version, key_length, key_cipher; uint16_t key_flags, key_index; uint8_t key[64];
};
struct assoc_request {                                                                            // legacy: 592 bytes
  uint32_t version; uint16_t mode, auth_lower, auth_upper, unused;
  assoc_parameters network; uint8_t rest[0x250 - 0x88];
};
// 24A446 IO80211 __performAssociation uses 32-bit authentication fields. The network
// prefix moves by four bytes; the trailing fields also grow. Both requests use version 1.
struct assoc_request27 {                                                                          // 656 bytes
  uint32_t version; uint16_t mode, unused; uint32_t auth_lower, auth_upper;
  assoc_parameters network; uint8_t rest[0x290 - 0x8c];
};
struct link_event { uint8_t down, unused0[3]; int32_t rssi; uint16_t snr, noise; uint8_t unused1[4]; uint8_t involuntary, unused2[3]; uint32_t reason, subreason; uint8_t unused3[4]; };
static_assert(sizeof(scan_result) == 1164 && __builtin_offsetof(scan_result, ssid_length) == 0x60 && __builtin_offsetof(scan_result, age_ms) == 0x84 &&
              __builtin_offsetof(scan_result, elements) == 0x8c, "scan result layout");
static_assert(sizeof(assoc_parameters) == 0x7c && __builtin_offsetof(assoc_parameters, key) == 0x3c &&
              __builtin_offsetof(assoc_parameters, key_length) == 0x30 &&
              __builtin_offsetof(assoc_parameters, key_cipher) == 0x34, "association network prefix");
static_assert(sizeof(assoc_request) == 592 && __builtin_offsetof(assoc_request, network) == 0x0c, "legacy association layout");
static_assert(sizeof(assoc_request27) == 656 && __builtin_offsetof(assoc_request27, network) == 0x10, "24A446 association layout");
static_assert(sizeof(channels_list) == 4824, "channel list layout");
static_assert(sizeof(link_event) == 32, "link event layout");

struct LastJoin{bool valid;uint8_t ssid[32];uint32_t ssidLen;uint8_t bssid[6];bool hasBssid;char pass[65];uint32_t passLen;};
static LastJoin gLast, gKeep;   // D398: gKeep is the last join of this boot, RAM only, for the serial rejoin command
static LastJoin gVerifiedJoin;  // Stage 12t: last join that completed NW_RES_OK (ready for persistent daemon save)
static volatile uint32_t gVerifiedSeq; // Stage 12t: monotonically bumped on every NW_RES_OK with valid gKeep
static volatile bool gAutoJoinGuard;   // Stage 12t: ignore unsolicited wifid kDisassociate/kDeauth on boot auto-join
static bool gPower=true,gLinkSuppressed,gKeepJoin,gKeyed,gUserJoin,gAssocModern,gJoinPending;
static int gAssocResult=kAssocPending;
static unsigned gScanCursor,gScanning;
static uint8_t gDirSsid[32]; static unsigned gDirLen; static uint64_t gDirAtNs;   // D395: the name of the last directed (hidden network) scan
static uint32_t gLogged[256/32];
static void log(int level,const char *fmt,...) __attribute__((format(printf,2,3)));
static void log(int level,const char *fmt,...){char line[160];va_list ap;va_start(ap,fmt);vsnprintf(line,sizeof line,fmt,ap);va_end(ap);IOLog("WIFI-MOD[a80211 %d]: %s\n",level,line);}

void post_event(uint32_t code, const void *payload, size_t length) {
  char name[16] = "en0";
  struct kev_msg msg; memset(&msg, 0, sizeof msg);
  msg.vendor_code = KEV_VENDOR_APPLE; msg.kev_class = 6; msg.kev_subclass = 1; msg.event_code = code;
  msg.dv[0].data_length = sizeof name; msg.dv[0].data_ptr = name;
  msg.dv[1].data_length = static_cast<uint32_t>(length); msg.dv[1].data_ptr = const_cast<void *>(payload);
  const int error = mza_kev_post(&msg);
  if (code != kEvScanDone || error) log(6, "wifi-net: event %u bytes %u -> %d", code, static_cast<unsigned>(length), error);
}
// link state for the network configuration: the interface's flags and the stack's own link events
void post_link_down(bool involuntary, int reason) {
  mzaPostLink(false);
  link_event ev{}; ev.down = 1; ev.involuntary = involuntary; ev.reason = static_cast<uint32_t>(reason);
  post_event(kEvLinkChanged, &ev, sizeof ev);
  post_event(kEvSsidChanged, nullptr, 0); post_event(kEvBssidChanged, nullptr, 0);
}
void post_association_result() {
  if (gAssocModern) {
    assoc_event27 event{}; event.result = gAssocResult; event.has_result = 1;
    nw_wifi_status current; nw_wifi_status_get(&current);
    memcpy(event.attempts[0], current.bssid, 6);
    post_event(kEvAssocDone, &event, sizeof event);
  } else post_event(kEvAssocDone, nullptr, 0);
}
void disconnect_user() {
  // The unattended test join (wifi-aj=2) keeps its network: the wireless daemon, which did not make this association, asks to
  // leave it within seconds (run108: joined three times, "link lost: reason 3" four times, no address).
  if (gKeepJoin) { log(6, "wifi-net: a disconnect request is not carried out (wifi-aj=2)"); return; }
  const bool pending = __atomic_exchange_n(&gJoinPending, false, __ATOMIC_ACQ_REL);
  gUserJoin = true; gLinkSuppressed = true; gAssocResult = kAssocFailed;
  nw_wifi_disconnect();
  
  // A requested disconnect suppresses the station's link_lost callback. Notify
  // both BSD and Apple80211 here, before asynchronous firmware teardown completes.
  log(6, "wifi-net: explicit link down");
  post_link_down(false, 0);
  if (pending) post_association_result();
}
int drain_disconnect() {
  disconnect_user(); 
  // Ioctls run on the requesting process, independently of the station worker.
  // Do not replace its one-slot DISCONNECT request with CONNECT before teardown.
  for (unsigned waited = 0; waited < 2000; waited += 10) {
    nw_wifi_status current; nw_wifi_status_get(&current);
    if (current.state < NW_STA_AUTH) return 0;
    IOSleep(10);
  }
  log(4, "wifi-net: disconnect did not drain within 2000 ms");
  return ETIMEDOUT;
}
void visible_status(nw_wifi_status &st) {
  nw_wifi_status_get(&st);
  if (!gPower || gLinkSuppressed) {
    st.state = NW_STA_IDLE; st.ssid_len = 0; memset(st.ssid, 0, sizeof st.ssid);
    memset(st.bssid, 0, sizeof st.bssid); st.freq_mhz = 0; st.signal_dbm = 0;
  }
}

// ---- what the module tells us ----
void on_scan_done() { __atomic_store_n(&gScanning, 0u, __ATOMIC_RELEASE); gScanCursor = 0; post_event(kEvScanDone, nullptr, 0); }
// A scan answered from the cache finishes after the time a short scan takes: answered at once, the daemon asks again straight away.
thread_call_t gCachedScan;
void cached_scan_done(thread_call_param_t, thread_call_param_t) { on_scan_done(); }
void on_connect_done(int result) {
  if (!gPower || gLinkSuppressed) {
    log(6, "wifi-net: ignore join completion after explicit disconnect: %d", result);
    return;
  }
  nw_wifi_status snapshot; nw_wifi_status_get(&snapshot);
  if (result == NW_RES_OK && snapshot.state != NW_STA_UP) {
    log(6, "wifi-net: ignore authorization without an active link"); return;
  }
  gAssocResult = result == NW_RES_OK ? kAssocOk : result == NW_RES_BAD_KEY ? kAssocBadKey : result == NW_RES_TIMEOUT ? kAssocTimeout : kAssocFailed;
  const bool pending = __atomic_exchange_n(&gJoinPending, false, __ATOMIC_ACQ_REL);
  log(6, "wifi-net: join finished: module result %d", result);
  mzaPostLink(result == NW_RES_OK);
  if (pending) post_association_result();
  if (result == NW_RES_OK) {
    if (gKeep.valid && gKeep.ssidLen > 0 && gKeep.ssidLen <= 32) {
      gVerifiedJoin = gKeep;
      const uint32_t seq = __atomic_add_fetch(&gVerifiedSeq, 1u, __ATOMIC_RELEASE);
      log(6, "wifi-net: Stage12t verified join #%u ready for save (ssidLen=%u, keyLen=%u)", seq, gVerifiedJoin.ssidLen, gVerifiedJoin.passLen);
    }
    post_event(kEvSsidChanged, nullptr, 0); post_event(kEvBssidChanged, nullptr, 0);
    nw_wifi_status st; nw_wifi_status_get(&st);
    link_event ev; memset(&ev, 0, sizeof ev); ev.rssi = st.signal_dbm; ev.noise = static_cast<uint16_t>(-95); ev.snr = st.signal_dbm > -95 ? st.signal_dbm + 95 : 0;
    post_event(kEvLinkChanged, &ev, sizeof ev);
  }
}
void on_link_lost(int reason) {
  log(6, "wifi-net: link lost: reason %d", reason);
  gAssocResult = kAssocFailed;
  post_link_down(true, reason);
}
void on_link_update(const nw_wifi_status *status) {
  if (!gPower || gLinkSuppressed || status->state != NW_STA_UP || status->signal_dbm >= 0) return;
  link_event event{}; event.rssi = status->signal_dbm;
  event.noise = static_cast<uint16_t>(-95); event.snr = status->signal_dbm > -95 ? status->signal_dbm + 95 : 0;
  post_event(kEvLinkChanged, &event, sizeof event);
}
void fill_channel(channel &c, uint32_t mhz) {
  c.version = 1;
  if (mhz >= 4900) { c.channel = (mhz - 5000) / 5; c.flags = 0x2 | 0x10; } else { c.channel = mhz == 2484 ? 14 : (mhz - 2407) / 5; c.flags = 0x2 | 0x8; }
}
void fill_result(scan_result &r, const nw_bss_info &b) {
  memset(&r, 0, sizeof r); r.version = 1; fill_channel(r.ch, b.freq_mhz); r.noise_known = 1; r.noise = -95; r.rssi = b.signal_dbm; r.snr = b.signal_dbm + 95;
  r.beacon_interval = b.beacon_int; r.capability = b.caps; memcpy(r.bssid, b.bssid, 6); r.ssid_length = b.ssid_len; memcpy(r.ssid, b.ssid, 32);
  r.age_ms = b.age_ms; r.elements_length = b.ie_len > sizeof r.elements ? sizeof r.elements : b.ie_len; memcpy(r.elements, b.ie, r.elements_length);
  r.rate_count = 0;
}
int copy_out(const apple80211req &rq, const void *src, size_t size) {
  if (rq.req_len == 0 || !rq.req_data) return EINVAL;
  const size_t n = rq.req_len < size ? rq.req_len : size;
  if (rq.req_kernel) { memcpy(reinterpret_cast<void *>(rq.req_data), src, n); return 0; }
  return copyout(src, rq.req_data, n);
}
// A get that gives no buffer takes a single value in req_val; one with a buffer gets {version, value}.
int answer_value(apple80211req &rq, uint32_t value) {
  if (rq.req_len == 0 || !rq.req_data) { rq.req_val = static_cast<int32_t>(value); return 0; }
  const uint32_t w[2] = { 1, value }; return copy_out(rq, w, sizeof w);
}
// The raw bytes, their length in req_len.
int answer_bytes(apple80211req &rq, const void *src, uint32_t size) {
  if (!rq.req_data) return EINVAL;
  const uint32_t n = rq.req_len < size ? rq.req_len : size; rq.req_len = size;
  // A request the kernel made (the user client's) carries a kernel buffer: copyout refuses it with EFAULT.
  if (rq.req_kernel) { memcpy(reinterpret_cast<void *>(rq.req_data), src, n); return 0; }
  return copyout(src, rq.req_data, n);
}
int copy_in(const apple80211req &rq, void *dst, size_t size) {
  if (!rq.req_data) return EINVAL;
  memset(dst, 0, size);
  const size_t n = rq.req_len < size ? rq.req_len : size;
  if (rq.req_kernel) { memcpy(dst, reinterpret_cast<const void *>(rq.req_data), n); return 0; }
  return copyin(rq.req_data, dst, n);
}
int copy_association(const apple80211req &rq, assoc_parameters &out) {
  // Select only an observed wire layout, never infer it from credential contents.
  if (rq.req_len != sizeof(assoc_request) && rq.req_len != sizeof(assoc_request27)) {
    log(4, "wifi-net: unsupported association layout: %u bytes", rq.req_len);
    return EINVAL;
  }
  union { assoc_request legacy; assoc_request27 current; } wire;
  int error = copy_in(rq, &wire, sizeof wire);
  if (!error) {
    if (rq.req_len == sizeof(assoc_request27)) {
      if (wire.current.version != 1) error = EINVAL;
      else { out = wire.current.network; log(6, "wifi-net: join auth lower %x upper %x", wire.current.auth_lower, wire.current.auth_upper); }
    } else {
      if (wire.legacy.version != 1) error = EINVAL;
      else { out = wire.legacy.network; log(6, "wifi-net: join auth lower %x upper %x", wire.legacy.auth_lower, wire.legacy.auth_upper); }
    }
  }
  memset(&wire, 0, sizeof wire);
  return error;
}
unsigned gResultsShown;
// The regulatory country as the access points announce it (802.11d: the Country element, id 7, of the strongest network that has one), else "XX".
void country(char cc[3]) {
  cc[0] = 'X'; cc[1] = 'X'; cc[2] = 0; int best = -200; nw_bss_info b;
  for (int i = 0, n = nw_wifi_bss_count(); i < n; ++i) {
    if (nw_wifi_bss_get(i, &b) || b.signal_dbm <= best) continue;
    for (unsigned o = 0; o + 2 <= b.ie_len && o + 2 + b.ie[o + 1] <= b.ie_len; o += 2 + b.ie[o + 1])
      if (b.ie[o] == 7 && b.ie[o + 1] >= 2 && b.ie[o + 2] >= 'A' && b.ie[o + 2] <= 'Z' && b.ie[o + 3] >= 'A' && b.ie[o + 3] <= 'Z') {
        cc[0] = static_cast<char>(b.ie[o + 2]); cc[1] = static_cast<char>(b.ie[o + 3]); best = b.signal_dbm; break; }
  }
}
int map_state(unsigned s) { switch (s) { case NW_STA_SCANNING: return 1; case NW_STA_AUTH: return 2; case NW_STA_ASSOC: case NW_STA_KEYS: return 3; case NW_STA_UP: return 4; default: return 0; } }

static uint64_t gReqLogUntilNs; static unsigned gReqSeen[96];
int apple80211_inner(bool set, apple80211req &rq);
int apple80211(bool set, apple80211req &rq) {
  // D399: for 60 s after a join every request type the daemon makes is logged with its result (three times per type and result), to see which answer
  // makes it call the link unassociated. No payload is logged.
  const int rc = apple80211_inner(set, rq);
  uint64_t t = mach_absolute_time(), ns; absolutetime_to_nanoseconds(t, &ns);
  if (set && rq.req_type == kAssociate) { gReqLogUntilNs = ns + 60000000000ull; memset(gReqSeen, 0, sizeof gReqSeen); }
  if (ns < gReqLogUntilNs && rq.req_type != kScanResult) {
    const unsigned key = (static_cast<unsigned>(rq.req_type) * 4u + (set ? 2u : 0u) + (rc ? 1u : 0u)) % 96u;
    if (gReqSeen[key]++ < 3) log(6, "wifi-net: D399 %s type %d -> %d", set ? "set" : "get", rq.req_type, rc);
  }
  return rc;
}
// D400: a hidden network keeps an empty name in the list, and the daemon then does not find the network it is joined to. The joined access point is
// reported with the joined name (both the name field and the name element).
void name_joined_bss(nw_bss_info &b, const nw_wifi_status &st) {
  if (st.state < NW_STA_ASSOC || !st.ssid_len || st.ssid_len > 32 || memcmp(b.bssid, st.bssid, 6)) return;
  bool blank = true; for (unsigned i = 0; i < b.ssid_len && i < 32; i++) if (b.ssid[i]) blank = false;
  if (!blank) return;
  if (b.ie_len >= 2 && b.ie[0] == 0 && b.ie_len >= 2u + b.ie[1]) {
    const unsigned old = b.ie[1], rest = b.ie_len - 2u - old;
    if (2u + st.ssid_len + rest <= sizeof b.ie) {
      memmove(b.ie + 2 + st.ssid_len, b.ie + 2 + old, rest); b.ie[1] = st.ssid_len; memcpy(b.ie + 2, st.ssid, st.ssid_len);
      b.ie_len = static_cast<uint16_t>(2u + st.ssid_len + rest); } }
  b.ssid_len = st.ssid_len; memset(b.ssid, 0, sizeof b.ssid); memcpy(b.ssid, st.ssid, st.ssid_len);
  static unsigned said; if (said++ < 8) log(6, "wifi-net: D400 joined hidden network reported by name, length %u", st.ssid_len);
}
int apple80211_inner(bool set, apple80211req &rq) {
  nw_wifi_status st; visible_status(st);
  const int type = rq.req_type;
  // (not on the stack: the largest answer is 4824 bytes)
  union Out { uint8_t raw[5120]; channels_list chans; scan_result res; };
  Out *outp = static_cast<Out *>(IOMallocData(sizeof(Out)));
  if (!outp) return ENOMEM;
  memset(outp, 0, sizeof(Out));
  struct Free { Out *p; ~Free() { IOFreeData(p, sizeof(Out)); } } freeOut{outp};
  Out &out = *outp;
  uint32_t *w = reinterpret_cast<uint32_t *>(out.raw);
  if (set) {
    switch (type) {
    case kPower: { uint32_t in[6]; if (copy_in(rq, in, sizeof in)) return EFAULT; gUserJoin = true; gPower = in[2] != 0; log(6, "wifi-net: power set %u", in[2]); if (!gPower) { gAutoJoinGuard = false; disconnect_user(); } nw_wifi_power(gPower);  post_event(kEvPowerChanged, nullptr, 0); return 0; }
    case kScanReq: case kScanReqMultiple: {
      if (!gPower) return ENETDOWN;
      if (gLinkSuppressed) {
        nw_wifi_status current; nw_wifi_status_get(&current);
        if (current.state >= NW_STA_AUTH) return EBUSY; // preserve pending teardown
      }
      uint8_t buf[0x80]; if (copy_in(rq, buf, sizeof buf)) return EFAULT;
      uint32_t ssidLength; memcpy(&ssidLength, buf + 16, 4); const uint8_t *ssid = buf + 20;
      uint32_t scanType = 0; if (type == kScanReq) memcpy(&scanType, buf + 0x34, 4);
      if (ssidLength && ssidLength <= 32) { memcpy(gDirSsid, ssid, ssidLength); gDirLen = ssidLength; log(6, "wifi-net: D395 directed scan for a hidden network, name length %u", ssidLength); }
      if (ssidLength && ssidLength <= 32) { uint64_t t = mach_absolute_time(), ns; absolutetime_to_nanoseconds(t, &ns); gDirAtNs = ns; }   // D397: the name is kept 60 s, general scans do not clear it
      { static unsigned seen; if (gDirLen && seen++ < 40) log(6, "wifi-net: D397 scan request type %u, ssid length %u, name held %u", scanType, ssidLength, gDirLen); }
      { static unsigned said; if (said++ < 16) log(6, "wifi-net: scan request: scan type %u, ssid length %u, %d networks held", scanType, ssidLength, nw_wifi_bss_count()); }
      // The held results are asked for: the list is read from its start and no scan runs (none held yet: a scan, as for the other types).
      if (scanType == kScanTypeCached && nw_wifi_bss_count() > 0) { gScanCursor = 0; gResultsShown = 24; return 0; }
      // joining or joined: a scan takes the radio off channel for seconds and the access point's beacons and handshake frames are missed, so
      // the daemon gets the last results instead
      static uint64_t realScanNs; uint64_t scanNowNs; absolutetime_to_nanoseconds(mach_absolute_time(), &scanNowNs);
      const bool offHold = meizu21_screen_off() && realScanNs && scanNowNs - realScanNs < 60000000000ULL;   // D442
      { static unsigned held; if (offHold && (++held <= 4 || held % 64 == 0)) log(6, "wifi-net: D442 screen off, scan %u answered from the cache", held); }
      if ((st.state >= NW_STA_AUTH || offHold) && nw_wifi_bss_count() > 0) {
        if (!gCachedScan) gCachedScan = thread_call_allocate(cached_scan_done, nullptr);
        static unsigned answered; if (++answered <= 8 || answered % 64 == 0) log(6, "wifi-net: scan %u while joined: answered from the cache", answered);
        gScanning = 1; gScanCursor = 0; gResultsShown = 24; uint64_t at; clock_interval_to_deadline(2000, kMillisecondScale, &at); thread_call_enter_delayed(gCachedScan, at); return 0; }
      gScanning = 1; gScanCursor = 0; gResultsShown = 0; realScanNs = scanNowNs;
      int result = nw_wifi_scan(ssidLength && ssidLength <= 32 ? ssid : nullptr, ssidLength <= 32 ? ssidLength : 0);
      if (result) { __atomic_store_n(&gScanning, 0u, __ATOMIC_RELEASE); return ENETDOWN; }
       return 0; }
    case kAssociate: {
      assoc_parameters a{};
      struct Clear { assoc_parameters &p; ~Clear() { memset(&p, 0, sizeof p); } } clear{a};
      int error = copy_association(rq, a); if (error) return error;
      if (!a.ssid_length || a.ssid_length > 32 || a.key_length > 64) return EINVAL;
      // The station accepts open networks, WPA passphrases and a 32-byte PMK.
      // Do not silently interpret an unknown cipher as a password or an open network.
      if (a.key_length && !((a.key_cipher == 6 && a.key_length == 32) ||
                            (a.key_cipher == 10 && a.key_length >= 8 && a.key_length <= 63))) return EINVAL;
      const bool hasBssid = (a.bssid[0] | a.bssid[1] | a.bssid[2] | a.bssid[3] | a.bssid[4] | a.bssid[5]) != 0;
      const bool hasKey = a.key_length != 0 && a.key_length <= 64;
      if (!gPower) return ENETDOWN;
      // Consult the physical snapshot too: a just-requested disconnect may not
      // have drained yet, even though getters already report the link as down.
      nw_wifi_status current; nw_wifi_status_get(&current);
      if (current.state >= NW_STA_AUTH) {
        // A matching name does not authenticate the supplied credential.
        // Each explicit request must obtain its own authorization result.
        log(6, "wifi-net: switching network: draining state %u", current.state);
        int error = drain_disconnect(); if (error) return error;
        if (!gPower) return ENETDOWN;
      }
      char pass[65]; memset(pass, 0, sizeof pass); if (hasKey) memcpy(pass, a.key, a.key_length);
      // cipher 6: the daemon already derived the pairwise master key (32 bytes); the module takes it as 64 hex digits
      unsigned keyLength = a.key_length;
      if (hasKey && a.key_cipher == 6 && a.key_length == 32) { static const char hex[] = "0123456789abcdef"; for (int i = 0; i < 32; i++) { pass[2 * i] = hex[a.key[i] >> 4]; pass[2 * i + 1] = hex[a.key[i] & 15]; } keyLength = 64; }
      gDirLen = 0;
      gAssocResult = kAssocPending; gAssocModern = rq.req_len == sizeof(assoc_request27);
      gAutoJoinGuard = false;
      gUserJoin = true; gLinkSuppressed = false;
      __atomic_store_n(&gJoinPending, true, __ATOMIC_RELEASE);
      log(6, "wifi-net: join: layout %u, ssid length %u, bssid given %d, key length %u cipher %u", rq.req_len, a.ssid_length, hasBssid, a.key_length, a.key_cipher);
      gKeyed = hasKey; int r = nw_wifi_connect(a.ssid, a.ssid_length, hasBssid ? a.bssid : nullptr, hasKey ? pass : nullptr, hasKey ? keyLength : 0);
      memset(&gLast, 0, sizeof gLast);
      if (!r) { gLast.valid = true; gLast.ssidLen = a.ssid_length; memcpy(gLast.ssid, a.ssid, a.ssid_length); gLast.hasBssid = hasBssid; memcpy(gLast.bssid, a.bssid, 6);
                gLast.passLen = hasKey ? keyLength : 0; if (hasKey) memcpy(gLast.pass, pass, keyLength); 
                gKeep = gLast; log(6, "wifi-net: D398 join kept in RAM for rejoin (ssid length %u, key length %u)", gKeep.ssidLen, gKeep.passLen); }
      if (!r) {}
      else { gAssocResult = kAssocFailed; __atomic_store_n(&gJoinPending, false, __ATOMIC_RELEASE); }
      memset(pass, 0, sizeof pass); memset(&a, 0, sizeof a);
      return r ? EINVAL : 0; }
    case kDisassociate: case kDeauth:
      if (gAutoJoinGuard) {
        static unsigned guardHits;
        if (++guardHits <= 8 || guardHits % 32 == 0) log(6, "wifi-net: Stage12t auto-join guard ignored wifid disconnect (%u)", guardHits);
        return 0;
      }
      log(6, "wifi-net: leave"); memset(&gLast, 0, sizeof gLast); disconnect_user(); return 0;
    case kScanCacheClear: case kLocale: case kCountryCode: case kPowerSave: case kAuthType: case kCipherKey: return 0;
    case kAbortScan: return 0;   // accepted; a running scan still runs to its end (seconds) and reports it
    default: return 0;   // an unknown setting is acknowledged and ignored
    }
  }
  switch (type) {
  case kPower: w[0] = 1; w[1] = 1; w[2] = gPower && st.state != NW_STA_OFF ? 1 : 0; return copy_out(rq, w, 24);
  case kState: return answer_value(rq, static_cast<uint32_t>(gPower ? map_state(st.state) : 0));
  case kOpMode: return answer_value(rq, 1);   // station
  case kAuthType: w[0] = 1; w[1] = 1; w[2] = gKeyed ? 0x10 : 0; w[3] = 0; return copy_out(rq, w, 16);   // {version, lower: open system, upper: WPA2 personal, extension}
  case kPowerSave: return answer_value(rq, 0);
  case kCardCaps: {   // a bitmap, bit n in byte n / 8: AES, AES-CCM, power management, short slot and preamble, WPA2, WME, short guard interval at 20 MHz
    // and 46: the end of a scan is reported by the scan-done event. The framework's scan (IO80211 26C5035r, Apple80211Scan) waits for
    // that event, up to 20 s, only with this bit; without it the results are read the moment the request returns, before the radio scanned.
    static const uint8_t has[] = { 2, 3, 6, 9, 10, 14, 17, 19, 46 };
    for (uint8_t b : has) out.raw[b / 8] |= static_cast<uint8_t>(1u << (b % 8));
    return answer_bytes(rq, out.raw, 12); }
  case kPhyMode: w[0] = 1; w[1] = 0x1 | 0x2 | 0x4 | 0x8 | 0x10 | 0x20 | 0x40; w[2] = st.state == NW_STA_UP ? 0x8 : 0; return copy_out(rq, w, 12);
  case kSsid: if (st.state < NW_STA_ASSOC) return ENOENT; return answer_bytes(rq, st.ssid, st.ssid_len);
  case kBssid: if (st.state < NW_STA_ASSOC) return ENOENT; return answer_bytes(rq, st.bssid, 6);
  case kChannel: if (st.state < NW_STA_AUTH) return ENOENT; w[0] = 1; fill_channel(*reinterpret_cast<channel *>(out.raw + 4), st.freq_mhz); return copy_out(rq, w, 16);
  case kRssi: case kNoise: {   // {version, radios, unit (0: dBm), per chain[4], aggregate, extension per chain[4], its aggregate}
    if (type == kRssi && st.state != NW_STA_UP) return ENOENT;
    const uint32_t v = static_cast<uint32_t>(type == kRssi ? static_cast<int32_t>(st.signal_dbm) : -95);
    w[0] = 1; w[1] = 1; w[2] = 0; for (int i = 3; i < 13; i++) w[i] = v; return copy_out(rq, w, 13 * 4); }
  case kRate: return answer_value(rq, st.state == NW_STA_UP ? st.tx_rate_100kbps / 10 : 0);
  case kTxPower: return answer_value(rq, 15);
  case kDriverVersion: case kHardwareVersion: { const char *v = type == kDriverVersion ? "nativewifi 1" : "WCN7850"; strlcpy(reinterpret_cast<char *>(out.raw), v, 256); return copy_out(rq, out.raw, 256); }
  case kCountryCode: { char cc[3]; country(cc); return answer_bytes(rq, cc, 3); }   // the two letters and a NUL (the daemon asks with a 3-byte buffer)
  case kAssociateResult: return answer_value(rq, static_cast<uint32_t>(gAssocResult));
  case kSupportedChannels: case kHwSupportedChannels: {
    out.chans.version = 1; unsigned n = 0;
    static const uint16_t known[] = { 2412, 2417, 2422, 2427, 2432, 2437, 2442, 2447, 2452, 2457, 2462, 5180, 5200, 5220, 5240, 5745, 5765, 5785, 5805, 5825 };
    for (uint16_t f : known) { fill_channel(*reinterpret_cast<channel *>(&out.chans.list[n]), f); out.chans.list[n].flags |= 0x80; n++; }
    out.chans.count = n; return copy_out(rq, &out.chans, sizeof out.chans); }
  case kScanResult: {
    nw_bss_info b; const int count = nw_wifi_bss_count();
    if (gDirLen) { uint64_t t = mach_absolute_time(), ns; absolutetime_to_nanoseconds(t, &ns); if (ns - gDirAtNs > 60000000000ull) gDirLen = 0; }
    // D395: a hidden network never shows its name in the list, so the daemon's directed scan finds nothing and reports "network not found" without
    // asking to join. When the asked-for name is not in the list, one entry with that name is added; the join then goes by name only.
    bool named = false;
    if (gDirLen) for (int i = 0; i < count && !named; i++) { nw_bss_info t; if (!nw_wifi_bss_get(i, &t) && t.ssid_len == gDirLen && !memcmp(t.ssid, gDirSsid, gDirLen)) named = true; }
    const bool extra = gDirLen && !named;   // D396: the added entry is the first one the daemon reads
    if (extra && gScanCursor == 0) {
      memset(&b, 0, sizeof b); b.ssid_len = gDirLen; memcpy(b.ssid, gDirSsid, gDirLen); b.freq_mhz = 2437; b.signal_dbm = -60; b.caps = 0x1111; b.beacon_int = 100;
      uint8_t *e = b.ie; *e++ = 0; *e++ = gDirLen; memcpy(e, gDirSsid, gDirLen); e += gDirLen;
      static const uint8_t rsn[] = { 0x30, 0x14, 1, 0, 0, 0x0f, 0xac, 4, 1, 0, 0, 0x0f, 0xac, 4, 1, 0, 0, 0x0f, 0xac, 2, 0, 0 };
      memcpy(e, rsn, sizeof rsn); e += sizeof rsn; b.ie_len = static_cast<uint16_t>(e - b.ie);
      gScanCursor++; fill_result(out.res, b); log(6, "wifi-net: D395 scan result for the hidden network added (%u)", gScanCursor);
      return copy_out(rq, &out.res, sizeof out.res); }
    const unsigned idx = gScanCursor - (extra ? 1u : 0u);
    if (idx >= static_cast<unsigned>(count) || nw_wifi_bss_get(static_cast<int>(idx), &b)) { gScanCursor = 0; return EIO; }   // after the last record
    gScanCursor++; name_joined_bss(b, st); fill_result(out.res, b);
    if (gResultsShown < 24) { ++gResultsShown; log(6, "wifi-net: scan result %u: %u MHz, %d dBm, %.*s", gScanCursor, b.freq_mhz, b.signal_dbm, b.ssid_len, reinterpret_cast<const char *>(b.ssid)); }
    return copy_out(rq, &out.res, sizeof out.res); }
  case kCurrentNetwork: {
    if (st.state < NW_STA_ASSOC) return ENOENT;
    nw_bss_info b; const int count = nw_wifi_bss_count();
    for (int i = 0; i < count; i++) if (!nw_wifi_bss_get(i, &b) && !memcmp(b.bssid, st.bssid, 6)) {
      name_joined_bss(b, st); fill_result(out.res, b); out.res.rssi = st.signal_dbm;
      out.res.snr = st.signal_dbm > -95 && st.signal_dbm < 0 ? st.signal_dbm + 95 : 0;
      return copy_out(rq, &out.res, sizeof out.res);
    }
    return ENOENT; }
  default: return EOPNOTSUPP;
  }
}
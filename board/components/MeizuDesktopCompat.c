/* Native Darwin22/iOS16 development-root compatibility.
 * Renderer/persona adaptations derived from the pinned hakios reference
 * userland/src/inject.c. Native IOHID touch is used without an input shim.
 */
#include <CoreFoundation/CoreFoundation.h>
#include <mach/mach.h>
#include <objc/runtime.h>
#include <objc/message.h>
#include <stdlib.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <sys/sysctl.h>
#include <mach-o/dyld.h>
#include <stdarg.h>
#include <execinfo.h>
#include <dispatch/dispatch.h>
#include <dlfcn.h>
#include <pthread.h>
#include <sys/stat.h>
#include <dirent.h>
#include <errno.h>
static void event(int n){sysctlbyname("kern.meizu_ui_event",NULL,NULL,&n,sizeof(n));}
/* stderr of launchd jobs does not reach the phone's serial log; the kernel message buffer does. */
static void say(const char *fmt,...){
 char b[240];va_list ap;va_start(ap,fmt);vsnprintf(b,sizeof b,fmt,ap);va_end(ap);
 fprintf(stderr,"%s\n",b);sysctlbyname("kern.meizu_ui_log",NULL,NULL,b,strlen(b)+1);
}
static void say_cf(const char *tag,CFTypeRef o){
 CFStringRef d=o?CFCopyDescription(o):NULL;char buf[3000];
 if(!d||!CFStringGetCString(d,buf,sizeof buf,kCFStringEncodingUTF8)){say("%s(none)",tag);if(d)CFRelease(d);return;}
 for(char *c=buf;*c;c++)if(*c=='\n'||*c=='\t')*c=' ';
 size_t n=strlen(buf);for(size_t i=0;i<n && i<2400;i+=170)say("%s%.170s",i?"... ":tag,buf+i);
 CFRelease(d);
}
extern const void *_dyld_get_shared_cache_range(size_t *);
static uintptr_t slide;
#define MEIZU_COMPAT_PREFS "/private/var/mobile/Library/Preferences/com.meizu.compat.plist"
static double g_meizu_vol_y_ratio = 0.39;
static long g_meizu_di_subtype = 2556;
static double g_meizu_di_y_offset = -5.0;
static time_t g_meizu_prefs_sec = -1;
static long g_meizu_prefs_nsec = -1;

typedef struct { double top, leading, bottom, trailing; } MeizuDirInsets;
typedef struct { double w, h; } MeizuCGSize;
typedef struct { double x, y, w, h; } MeizuCGRect;

static double g_di_base_top = 11.333333333333334;
static double g_di_pill_w = 96.0;
static double g_di_pill_h = 35.0;

static void meizu_prefs_refresh(void) {
 struct stat st;
 if (stat(MEIZU_COMPAT_PREFS, &st) != 0) {
  if (g_meizu_prefs_sec != -2) {
   g_meizu_prefs_sec = -2;
   g_meizu_vol_y_ratio = 0.39;
   g_meizu_di_subtype = 2556;
   g_meizu_di_y_offset = -5.0;
  }
  return;
 }
 if (st.st_mtimespec.tv_sec == g_meizu_prefs_sec && st.st_mtimespec.tv_nsec == g_meizu_prefs_nsec) return;
 g_meizu_prefs_sec = st.st_mtimespec.tv_sec;
 g_meizu_prefs_nsec = st.st_mtimespec.tv_nsec;
 FILE *f = fopen(MEIZU_COMPAT_PREFS, "rb");
 if (!f) return;
 uint8_t buf[8192];
 size_t n = fread(buf, 1, sizeof(buf), f);
 fclose(f);
 if (!n) return;
 CFDataRef data = CFDataCreate(kCFAllocatorDefault, buf, (CFIndex)n);
 if (!data) return;
 CFPropertyListRef pl = CFPropertyListCreateWithData(kCFAllocatorDefault, data, kCFPropertyListImmutable, NULL, NULL);
 CFRelease(data);
 if (!pl || CFGetTypeID(pl) != CFDictionaryGetTypeID()) { if (pl) CFRelease(pl); return; }
 CFDictionaryRef dict = (CFDictionaryRef)pl;
 CFTypeRef v = CFDictionaryGetValue(dict, CFSTR("VolumeHudYRatio"));
 if (v && CFGetTypeID(v) == CFNumberGetTypeID()) {
  double r = 0.39;
  if (CFNumberGetValue((CFNumberRef)v, kCFNumberDoubleType, &r) && __builtin_isfinite(r)) {
   if (r < 0.20) r = 0.20;
   if (r > 0.72) r = 0.72;
   g_meizu_vol_y_ratio = r;
  }
 }
 CFTypeRef d = CFDictionaryGetValue(dict, CFSTR("DynamicIslandSubtype"));
 if (d && CFGetTypeID(d) == CFNumberGetTypeID()) {
  long s = 2556;
  if (CFNumberGetValue((CFNumberRef)d, kCFNumberLongType, &s)) g_meizu_di_subtype = s;
 }
 CFTypeRef y = CFDictionaryGetValue(dict, CFSTR("DynamicIslandYOffsetV2"));
 if (y && CFGetTypeID(y) == CFNumberGetTypeID()) {
  double dy = -5.0;
  if (CFNumberGetValue((CFNumberRef)y, kCFNumberDoubleType, &dy) && __builtin_isfinite(dy)) {
   if (dy < -10.0) dy = -10.0;
   if (dy > 4.0) dy = 4.0;
   g_meizu_di_y_offset = dy;
  }
 } else {
  g_meizu_di_y_offset = -5.0;
 }
 CFRelease(pl);
}

static double meizu_volume_y_ratio(void) { meizu_prefs_refresh(); return g_meizu_vol_y_ratio; }
static long meizu_dynamic_island_subtype(void) { meizu_prefs_refresh(); return g_meizu_di_subtype; }
static double meizu_di_y_offset(void) { meizu_prefs_refresh(); return g_meizu_di_y_offset; }

static MeizuCGRect meizu_di_pill_rect(double disp_w) {
 double top = g_di_base_top + meizu_di_y_offset();
 if (top < 2.0) top = 2.0;
 if (top > 20.0) top = 20.0;
 double w = g_di_pill_w;
 double h = g_di_pill_h;
 double x = (disp_w - w) * 0.5;
 if (x < 0.0) x = 0.0;
 return (MeizuCGRect){ x, top, w, h };
}

static long meizu_bs_home_button_type(id self, SEL sel) {
 (void)self; (void)sel;
 return 2;
}

static void install_home_button_fix(const char *proc_name) {
 Class cls = objc_getClass("BSPlatform");
 if (!cls) return;
 Method m = class_getInstanceMethod(cls, sel_registerName("homeButtonType"));
 if (!m) return;
 const uintptr_t imp = (uintptr_t)method_getImplementation(m);
 const char *enc = method_getTypeEncoding(m);
 if (imp == 0x18dd3ddccULL + slide && enc && (enc[0] == 'q' || enc[0] == 'Q' || enc[0] == 'l' || enc[0] == 'i')) {
  method_setImplementation(m, (IMP)meizu_bs_home_button_type);
  if (proc_name && !strcmp(proc_name, "SpringBoard")) {
   say("MEIZU DI: hooked -[BSPlatform homeButtonType] -> 2 (enc=%s)", enc);
  }
 } else if (proc_name && !strcmp(proc_name, "SpringBoard")) {
  say("MEIZU DI: BSPlatform homeButtonType ABI mismatch imp=%lx enc=%s",
      (unsigned long)(imp - slide), enc ? enc : "?");
 }
}

static void install_artwork_subtype_override(const char *proc_name) {
 const long want = meizu_dynamic_island_subtype() > 0 ? meizu_dynamic_island_subtype() : 2436;
 void *sym = dlsym(RTLD_DEFAULT, "SBFEffectiveArtworkSubtype");
 if (sym && (uintptr_t)sym == 0x18e5f03fcULL + slide) {
  long long prev = ((long long (*)(void))sym)();
  volatile int64_t *once = (volatile int64_t *)(0x1dd169dd8ULL + slide);
  volatile int64_t *val = (volatile int64_t *)(0x1dd169dd0ULL + slide);
  if (*val == prev && (prev == 2436 || prev == 2556)) {
   long long old_once = (long long)*once;
   *val = (int64_t)want;
   __sync_synchronize();
   *once = -1LL;
   __sync_synchronize();
   long long now = ((long long (*)(void))sym)();
   if (proc_name && !strcmp(proc_name, "SpringBoard")) {
    say("MEIZU DI: SBFEffectiveArtworkSubtype %lld -> %lld (old_once=%lld)", prev, now, old_once);
   }
  } else if (proc_name && !strcmp(proc_name, "SpringBoard")) {
   say("MEIZU DI: SBFEffectiveArtworkSubtype cache mismatch once=%lld val=%lld prev=%lld",
       (long long)*once, (long long)*val, prev);
  }
 }
 Class uis = objc_getClass("UIScreen");
 Method rb = uis ? class_getInstanceMethod(uis, sel_registerName("_referenceBounds")) : NULL;
 if (rb && (uintptr_t)method_getImplementation(rb) == 0x188e778a4ULL + slide) {
  volatile int64_t *uik_val = (volatile int64_t *)(0x1e1f30070ULL + slide);
  volatile int64_t *uik_once = (volatile int64_t *)(0x1e1f30068ULL + slide);
  *uik_val = (int64_t)want;
  __sync_synchronize();
  *uik_once = -1LL;
  if (proc_name && !strcmp(proc_name, "SpringBoard")) {
   say("MEIZU DI: UIKitCore artworkSubtype -> %ld", want);
  }
 }
}

/* ---------- SBUISystemApertureLayoutMetrics + MagiciansCurtain hooks ---------- */

static MeizuDirInsets (*aperture_min_insets_original)(id, SEL);
static MeizuCGSize (*aperture_sensor_size_original)(id, SEL);
static unsigned g_aperture_metrics_hooked;
static unsigned g_aperture_metrics_logged;
static unsigned g_aperture_size_logged;

static MeizuDirInsets meizu_aperture_min_edge_insets(id self, SEL sel) {
 MeizuDirInsets orig = aperture_min_insets_original(self, sel);
 if (__builtin_isfinite(orig.top) && orig.top > 4.0 && orig.top < 30.0) {
  g_di_base_top = orig.top;
 }
 const double dy = meizu_di_y_offset();
 double t = orig.top + dy;
 if (t < 2.0) t = 2.0;
 if (t > 20.0) t = 20.0;
 orig.top = t;
 if (!g_aperture_metrics_logged) {
  g_aperture_metrics_logged = 1;
  say("MEIZU DI: layoutMetrics top %.2f -> %.2f (dy=%.1f) pill=%.1fx%.1f",
      g_di_base_top, orig.top, dy, g_di_pill_w, g_di_pill_h);
 }
 return orig;
}

static MeizuCGSize meizu_aperture_sensor_size(id self, SEL sel) {
 MeizuCGSize orig = aperture_sensor_size_original(self, sel);
 MeizuCGSize out = { g_di_pill_w, g_di_pill_h };
 if (!g_aperture_size_logged) {
  g_aperture_size_logged = 1;
  say("MEIZU DI: sensorRegionSize %.1fx%.1f -> %.1fx%.1f",
      orig.w, orig.h, out.w, out.h);
 }
 return out;
}

static void (*magicians_curtain_layout_original)(id, SEL);
static void (*curtain_vc_set_view_original)(id, SEL, id);
static unsigned g_curtain_fix_hooked;
static unsigned g_magicians_hidden_logged;
static unsigned g_curtain_vc_hidden_logged;

static void meizu_magicians_curtain_layout(id self, SEL sel) {
 magicians_curtain_layout_original(self, sel);
 ((void (*)(id, SEL, BOOL))objc_msgSend)(self, sel_registerName("setHidden:"), YES);
 ((void (*)(id, SEL, double))objc_msgSend)(self, sel_registerName("setAlpha:"), 0.0);
 if (!g_magicians_hidden_logged) {
  g_magicians_hidden_logged = 1;
  say("MEIZU DI: _SBSystemApertureMagiciansCurtainView hidden (prevents black block over pill content)");
 }
}

static void meizu_curtain_vc_set_view(id self, SEL sel, id view) {
 curtain_vc_set_view_original(self, sel, view);
 if (view) {
  ((void (*)(id, SEL, BOOL))objc_msgSend)(view, sel_registerName("setHidden:"), YES);
  ((void (*)(id, SEL, double))objc_msgSend)(view, sel_registerName("setAlpha:"), 0.0);
  if (!g_curtain_vc_hidden_logged) {
   g_curtain_vc_hidden_logged = 1;
   say("MEIZU DI: CurtainVC curtainView hidden");
  }
 }
}

static void install_magicians_curtain_fix(void) {
 if (g_curtain_fix_hooked || meizu_dynamic_island_subtype() <= 0) return;
 Class mc = objc_getClass("_SBSystemApertureMagiciansCurtainView");
 Method mm = mc ? class_getInstanceMethod(mc, sel_registerName("layoutSubviews")) : NULL;
 const char *menc = mm ? method_getTypeEncoding(mm) : NULL;
 int ok1 = 0, ok2 = 0;
 if (mm && (uintptr_t)method_getImplementation(mm) == 0x1c4b422c4ULL + slide && menc && !strcmp(menc, "v16@0:8")) {
  magicians_curtain_layout_original = (void (*)(id, SEL))method_setImplementation(mm, (IMP)meizu_magicians_curtain_layout);
  ok1 = 1;
 } else {
  say("MEIZU DI: MagiciansCurtain ABI mismatch imp=%lx enc=%s",
      mm ? (unsigned long)((uintptr_t)method_getImplementation(mm) - slide) : 0UL, menc ? menc : "null");
 }
 Class cvc = objc_getClass("SBSystemApertureCurtainViewController");
 Method cm = cvc ? class_getInstanceMethod(cvc, sel_registerName("setCurtainView:")) : NULL;
 const char *cenc = cm ? method_getTypeEncoding(cm) : NULL;
 if (cm && (uintptr_t)method_getImplementation(cm) == 0x1c4c53e7cULL + slide && cenc && !strcmp(cenc, "v24@0:8@16")) {
  curtain_vc_set_view_original = (void (*)(id, SEL, id))method_setImplementation(cm, (IMP)meizu_curtain_vc_set_view);
  ok2 = 1;
 } else {
  say("MEIZU DI: CurtainVC setCurtainView ABI mismatch imp=%lx enc=%s",
      cm ? (unsigned long)((uintptr_t)method_getImplementation(cm) - slide) : 0UL, cenc ? cenc : "null");
 }
 if (ok1 || ok2) {
  g_curtain_fix_hooked = 1;
  say("MEIZU DI: curtain fix hooks installed (magician=%d vc=%d)", ok1, ok2);
 }
}

static void install_aperture_metrics_hook(void) {
 if (!g_aperture_metrics_hooked && meizu_dynamic_island_subtype() > 0) {
  Class cls = objc_getClass("SBUISystemApertureLayoutMetrics");
  if (!cls) {
   say("MEIZU DI: SBUISystemApertureLayoutMetrics missing");
  } else {
   Method m = class_getInstanceMethod(cls, sel_registerName("minimumScreenEdgeInsets"));
   const char *enc = m ? method_getTypeEncoding(m) : NULL;
   if (!m || !enc || strcmp(enc, "{NSDirectionalEdgeInsets=dddd}16@0:8") != 0) {
    say("MEIZU DI: minimumScreenEdgeInsets ABI mismatch (%s)", enc ? enc : "null");
   } else {
    aperture_min_insets_original = (MeizuDirInsets (*)(id, SEL))method_setImplementation(m, (IMP)meizu_aperture_min_edge_insets);
    g_aperture_metrics_hooked = 1;
    say("MEIZU DI: hooked -[SBUISystemApertureLayoutMetrics minimumScreenEdgeInsets] (dy=%.1f)", meizu_di_y_offset());
   }
   Method sm = class_getInstanceMethod(cls, sel_registerName("sensorRegionSize"));
   const char *senc = sm ? method_getTypeEncoding(sm) : NULL;
   if (sm && senc && !strcmp(senc, "{CGSize=dd}16@0:8")) {
    aperture_sensor_size_original = (MeizuCGSize (*)(id, SEL))method_setImplementation(sm, (IMP)meizu_aperture_sensor_size);
    say("MEIZU DI: hooked -[SBUISystemApertureLayoutMetrics sensorRegionSize] -> %.0fx%.0f", g_di_pill_w, g_di_pill_h);
   } else {
    say("MEIZU DI: sensorRegionSize ABI mismatch (%s)", senc ? senc : "null");
   }
  }
 }
 install_magicians_curtain_fix();
}

/* ---------- UISDisplayContext exclusionArea hook (replaces old notch rect over XPC) ---------- */

extern void objc_release(id);
static id (*uis_excl_original)(id, SEL);
static void (*uis_encode_xpc_original)(id, SEL, id);
static Class g_uis_ctx_cls;
static Class g_uis_rect_cls;
static Ivar g_uis_iv_excl;
static Ivar g_uis_iv_sub;
static id g_cached_excl_shape;
static double g_cached_excl_top = -9999.0;
static double g_cached_excl_w = -9999.0;
static unsigned g_uis_xpc_logged;

static int meizu_rect_needs_replace(MeizuCGRect cr, MeizuCGRect want) {
 if (!__builtin_isfinite(cr.w) || !__builtin_isfinite(cr.h) || !__builtin_isfinite(cr.y)) return 1;
 if (cr.w < 1.0 || cr.y < 1.5 || cr.w > 140.0) return 1;
 if (__builtin_fabs(cr.y - want.y) > 0.5 || __builtin_fabs(cr.w - want.w) > 0.5) return 1;
 return 0;
}

static id meizu_make_exclusion_shape(void) {
 if (!g_uis_rect_cls) return nil;
 MeizuCGRect r = meizu_di_pill_rect(360.0);
 id obj = ((id (*)(Class, SEL))objc_msgSend)(g_uis_rect_cls, sel_registerName("alloc"));
 if (!obj) return nil;
 return ((id (*)(id, SEL, MeizuCGRect))objc_msgSend)(obj, sel_registerName("initWithRect:"), r);
}

static id meizu_cached_exclusion_shape(void) {
 MeizuCGRect r = meizu_di_pill_rect(360.0);
 if (!g_cached_excl_shape ||
     __builtin_fabs(r.y - g_cached_excl_top) > 0.05 ||
     __builtin_fabs(r.w - g_cached_excl_w) > 0.05) {
  id fresh = meizu_make_exclusion_shape();
  if (fresh) {
   g_cached_excl_shape = fresh;
   g_cached_excl_top = r.y;
   g_cached_excl_w = r.w;
  }
 }
 return g_cached_excl_shape;
}

static id meizu_uis_exclusion_area(id self, SEL sel) {
 id orig = uis_excl_original(self, sel);
 if (meizu_dynamic_island_subtype() <= 0) return orig;
 if (!orig) return meizu_cached_exclusion_shape();
 if (g_uis_rect_cls && ((BOOL (*)(id, SEL, Class))objc_msgSend)(orig, sel_registerName("isKindOfClass:"), g_uis_rect_cls)) {
  MeizuCGRect r = ((MeizuCGRect (*)(id, SEL))objc_msgSend)(orig, sel_registerName("rect"));
  MeizuCGRect want = meizu_di_pill_rect(360.0);
  if (meizu_rect_needs_replace(r, want)) {
   return meizu_cached_exclusion_shape();
  }
 }
 return orig;
}

static void meizu_uis_encode_xpc(id self, SEL sel, id xpc_dict) {
 const long want_sub = meizu_dynamic_island_subtype();
 if (want_sub > 0) {
  if (g_uis_iv_excl) {
   id cur = object_getIvar(self, g_uis_iv_excl);
   MeizuCGRect want = meizu_di_pill_rect(360.0);
   MeizuCGRect cr = { 0, 0, 0, 0 };
   int need_replace = (cur == NULL);
   if (!need_replace && g_uis_rect_cls &&
       ((BOOL (*)(id, SEL, Class))objc_msgSend)(cur, sel_registerName("isKindOfClass:"), g_uis_rect_cls)) {
    cr = ((MeizuCGRect (*)(id, SEL))objc_msgSend)(cur, sel_registerName("rect"));
    if (meizu_rect_needs_replace(cr, want)) need_replace = 1;
   }
   if (need_replace) {
    id fresh = meizu_make_exclusion_shape();
    if (fresh) {
     object_setIvar(self, g_uis_iv_excl, fresh);
     if (cur && cur != g_cached_excl_shape) {
      objc_release(cur);
     }
     if (!g_uis_xpc_logged) {
      g_uis_xpc_logged = 1;
      say("MEIZU DI: UISDisplayContext XPC exclusionArea injected orig=(%.1f,%.1f,%.1f,%.1f) -> new=(%.1f,%.1f,%.1f,%.1f)",
          cr.x, cr.y, cr.w, cr.h, want.x, want.y, want.w, want.h);
     }
    }
   }
  }
  if (g_uis_iv_sub) {
   unsigned long *sub_p = (unsigned long *)((char *)self + ivar_getOffset(g_uis_iv_sub));
   if (*sub_p == 2436UL || *sub_p == 0UL) {
    *sub_p = (unsigned long)want_sub;
   }
  }
 }
 uis_encode_xpc_original(self, sel, xpc_dict);
}

static void install_display_context_exclusion_hook(const char *proc_name) {
 if (meizu_dynamic_island_subtype() <= 0) return;
 Class ctx_cls = objc_getClass("UISDisplayContext");
 Class rect_cls = objc_getClass("UISDisplaySingleRectShape");
 if (!ctx_cls || !rect_cls) {
  say("MEIZU DI: %s UISDisplayContext/Shape missing (%d/%d)",
      proc_name ? proc_name : "?", ctx_cls != NULL, rect_cls != NULL);
  return;
 }
 Method m_init = class_getInstanceMethod(rect_cls, sel_registerName("initWithRect:"));
 Method m_rect = class_getInstanceMethod(rect_cls, sel_registerName("rect"));
 Method m_excl = class_getInstanceMethod(ctx_cls, sel_registerName("exclusionArea"));
 Method m_enc = class_getInstanceMethod(ctx_cls, sel_registerName("encodeWithXPCDictionary:"));
 const char *e_init = m_init ? method_getTypeEncoding(m_init) : NULL;
 const char *e_rect = m_rect ? method_getTypeEncoding(m_rect) : NULL;
 const char *e_excl = m_excl ? method_getTypeEncoding(m_excl) : NULL;
 const char *e_enc  = m_enc  ? method_getTypeEncoding(m_enc)  : NULL;
 if (!m_init || (uintptr_t)method_getImplementation(m_init) != 0x193436944ULL + slide || !e_init ||
     strcmp(e_init, "@48@0:8{CGRect={CGPoint=dd}{CGSize=dd}}16") != 0 ||
     !m_rect || (uintptr_t)method_getImplementation(m_rect) != 0x19342545cULL + slide || !e_rect ||
     strcmp(e_rect, "{CGRect={CGPoint=dd}{CGSize=dd}}16@0:8") != 0 ||
     !m_excl || (uintptr_t)method_getImplementation(m_excl) != 0x193425518ULL + slide || !e_excl ||
     strcmp(e_excl, "@16@0:8") != 0 ||
     !m_enc || (uintptr_t)method_getImplementation(m_enc) != 0x193436c90ULL + slide || !e_enc ||
     strcmp(e_enc, "v24@0:8@16") != 0) {
  say("MEIZU DI: %s UISDisplayContext ABI mismatch", proc_name ? proc_name : "?");
  return;
 }
 g_uis_ctx_cls = ctx_cls;
 g_uis_rect_cls = rect_cls;
 g_uis_iv_excl = class_getInstanceVariable(ctx_cls, "_exclusionArea");
 g_uis_iv_sub = class_getInstanceVariable(ctx_cls, "_artworkSubtype");
 uis_excl_original = (id (*)(id, SEL))method_setImplementation(m_excl, (IMP)meizu_uis_exclusion_area);
 uis_encode_xpc_original = (void (*)(id, SEL, id))method_setImplementation(m_enc, (IMP)meizu_uis_encode_xpc);
 say("MEIZU DI: %s hooked UISDisplayContext exclusionArea + XPC (excl_iv=%d sub_iv=%d)",
     proc_name ? proc_name : "?", g_uis_iv_excl != NULL, g_uis_iv_sub != NULL);
}

/* ---------- _UIStatusBarVisualProvider_DynamicSplit geometry hooks ---------- */

static double (*dynamic_split_height_original)(id, SEL);
static double dynamic_split_height(id self, SEL sel) {
 const double h = dynamic_split_height_original(self, sel);
 double out = h + meizu_di_y_offset();
 if (out < 42.0) out = 42.0;
 return out;
}

static MeizuCGRect (*dynamic_split_sensor_rect_original)(id, SEL);
static unsigned g_sensor_rect_logged;
static MeizuCGRect dynamic_split_sensor_rect(id self, SEL sel) {
 MeizuCGRect orig = dynamic_split_sensor_rect_original(self, sel);
 double disp_w = ((double (*)(id, SEL))objc_msgSend)(self, sel_registerName("effectiveTargetDisplayWidth"));
 if (__builtin_isfinite(disp_w) && disp_w >= 280.0 && disp_w <= 500.0) {
  MeizuCGRect r = meizu_di_pill_rect(disp_w);
  if (!g_sensor_rect_logged) {
   g_sensor_rect_logged = 1;
   say("MEIZU UI: DynamicSplit sensorAreaRect orig=(%.1f,%.1f,%.1f,%.1f) -> new=(%.1f,%.1f,%.1f,%.1f) dispW=%.1f",
       orig.x, orig.y, orig.w, orig.h, r.x, r.y, r.w, r.h, disp_w);
  }
  return r;
 }
 return orig;
}

static MeizuDirInsets (*dynamic_split_edge_insets_original)(id, SEL);
static unsigned g_edge_insets_logged;
static MeizuDirInsets dynamic_split_edge_insets(id self, SEL sel) {
 MeizuDirInsets orig = dynamic_split_edge_insets_original(self, sel);
 double disp_w = ((double (*)(id, SEL))objc_msgSend)(self, sel_registerName("effectiveTargetDisplayWidth"));
 if (__builtin_isfinite(disp_w) && disp_w >= 280.0 && disp_w <= 375.0) {
  MeizuDirInsets out = { orig.top, 14.0, orig.bottom, 14.0 };
  if (!g_edge_insets_logged) {
   g_edge_insets_logged = 1;
   say("MEIZU UI: DynamicSplit edgeInsets (%.1f,%.1f,%.1f,%.1f) -> (%.1f,%.1f,%.1f,%.1f)",
       orig.top, orig.leading, orig.bottom, orig.trailing,
       out.top, out.leading, out.bottom, out.trailing);
  }
  return out;
 }
 return orig;
}

static int patch_mg_file(const char *path, long want_subtype) {
 FILE *f = fopen(path, "rb");
 if (!f) return -1;
 fseek(f, 0, SEEK_END);
 long fsz = ftell(f);
 fseek(f, 0, SEEK_SET);
 if (fsz <= 0 || fsz > 1048576) { fclose(f); return -2; }
 uint8_t *buf = (uint8_t *)malloc((size_t)fsz);
 if (!buf) { fclose(f); return -3; }
 size_t got = fread(buf, 1, (size_t)fsz, f);
 fclose(f);
 if (got != (size_t)fsz) { free(buf); return -4; }
 CFDataRef data = CFDataCreateWithBytesNoCopy(kCFAllocatorDefault, buf, (CFIndex)fsz, kCFAllocatorNull);
 CFPropertyListFormat fmt = kCFPropertyListBinaryFormat_v1_0;
 CFPropertyListRef pl = data ? CFPropertyListCreateWithData(kCFAllocatorDefault, data, kCFPropertyListMutableContainersAndLeaves, &fmt, NULL) : NULL;
 if (data) CFRelease(data);
 free(buf);
 if (!pl || CFGetTypeID(pl) != CFDictionaryGetTypeID()) { if (pl) CFRelease(pl); return -5; }
 CFMutableDictionaryRef root = (CFMutableDictionaryRef)pl;
 CFMutableDictionaryRef cacheExtra = (CFMutableDictionaryRef)CFDictionaryGetValue(root, CFSTR("CacheExtra"));
 if (!cacheExtra || CFGetTypeID(cacheExtra) != CFDictionaryGetTypeID()) {
  cacheExtra = CFDictionaryCreateMutable(kCFAllocatorDefault, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
  CFDictionarySetValue(root, CFSTR("CacheExtra"), cacheExtra);
  CFRelease(cacheExtra);
 }
 CFMutableDictionaryRef oPeik = (CFMutableDictionaryRef)CFDictionaryGetValue(cacheExtra, CFSTR("oPeik/9e8lQWMszEjbPzng"));
 if (!oPeik || CFGetTypeID(oPeik) != CFDictionaryGetTypeID()) {
  oPeik = CFDictionaryCreateMutable(kCFAllocatorDefault, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
  CFDictionarySetValue(cacheExtra, CFSTR("oPeik/9e8lQWMszEjbPzng"), oPeik);
  CFRelease(oPeik);
 }
 long target = want_subtype > 0 ? want_subtype : 2436;
 CFNumberRef cur = (CFNumberRef)CFDictionaryGetValue(oPeik, CFSTR("ArtworkDeviceSubType"));
 long curVal = -1;
 if (cur && CFGetTypeID(cur) == CFNumberGetTypeID()) CFNumberGetValue(cur, kCFNumberLongType, &curVal);
 if (curVal == target) {
  CFRelease(pl);
  say("MEIZU DI: MobileGestalt %s already ArtworkDeviceSubType=%ld", path, target);
  return 0;
 }
 CFNumberRef num = CFNumberCreate(kCFAllocatorDefault, kCFNumberLongType, &target);
 CFDictionarySetValue(oPeik, CFSTR("ArtworkDeviceSubType"), num);
 CFRelease(num);
 CFDataRef outData = CFPropertyListCreateData(kCFAllocatorDefault, pl, fmt, 0, NULL);
 CFRelease(pl);
 if (!outData) return -6;
 char tmp[512];
 snprintf(tmp, sizeof(tmp), "%s.tmp", path);
 FILE *wf = fopen(tmp, "wb");
 if (!wf) {
  int e = errno;
  CFRelease(outData);
  say("MEIZU DI: fopen %s failed errno=%d", tmp, e);
  return -7;
 }
 size_t outLen = (size_t)CFDataGetLength(outData);
 size_t wr = fwrite(CFDataGetBytePtr(outData), 1, outLen, wf);
 fclose(wf);
 CFRelease(outData);
 if (wr != outLen) { unlink(tmp); return -8; }
 chmod(tmp, 0644);
 if (rename(tmp, path) != 0) {
  int e = errno;
  unlink(tmp);
  say("MEIZU DI: rename %s failed errno=%d", path, e);
  return -9;
 }
 say("MEIZU DI: MobileGestalt patched %s ArtworkDeviceSubType=%ld (was %ld)", path, target, curVal);
 return 1;
}

static void apply_dynamic_island_gestalt(void) {
 const long want = meizu_dynamic_island_subtype();
 int touched = 0;
 const char *fixed = "/private/var/containers/Shared/SystemGroup/systemgroup.com.apple.mobilegestaltcache/Library/Caches/com.apple.MobileGestalt.plist";
 if (patch_mg_file(fixed, want) >= 0) touched++;
 DIR *d = opendir("/private/var/containers/Shared/SystemGroup");
 if (d) {
  struct dirent *e;
  while ((e = readdir(d))) {
   if (e->d_name[0] == '.') continue;
   char p[512];
   snprintf(p, sizeof(p), "/private/var/containers/Shared/SystemGroup/%s/Library/Caches/com.apple.MobileGestalt.plist", e->d_name);
   if (strcmp(p, fixed) != 0 && patch_mg_file(p, want) >= 0) touched++;
  }
  closedir(d);
 }
 if (!touched) say("MEIZU DI: no MobileGestalt cache file found/writable yet (want=%ld)", want);
}

static void probe_dynamic_island_state(void) {
 typedef int (*mgs32_fn)(CFStringRef, int);
 typedef long long (*sbf_sub_fn)(void);
 typedef long long (*sbf_home_fn)(void);
 typedef long long (*sbh_screen_fn)(void);
 typedef _Bool (*sbh_has_home_fn)(long long);
 mgs32_fn mg_s32 = (mgs32_fn)dlsym(RTLD_DEFAULT, "MGGetSInt32Answer");
 sbf_sub_fn sbf = (sbf_sub_fn)dlsym(RTLD_DEFAULT, "SBFEffectiveArtworkSubtype");
 sbf_home_fn sbf_home = (sbf_home_fn)dlsym(RTLD_DEFAULT, "SBFEffectiveHomeButtonType");
 sbh_screen_fn sbh_scr = (sbh_screen_fn)dlsym(RTLD_DEFAULT, "SBHScreenTypeForCurrentDevice");
 sbh_has_home_fn sbh_hh = (sbh_has_home_fn)dlsym(RTLD_DEFAULT, "SBHScreenTypeHasHomeButton");
 int mg_hb = mg_s32 ? mg_s32(CFSTR("JwLB44/jEB8aFDpXQ16Tuw"), -1) : -2;
 Class bs_cls = objc_getClass("BSPlatform");
 id bs_inst = bs_cls ? ((id (*)(Class, SEL))objc_msgSend)(bs_cls, sel_registerName("sharedInstance")) : NULL;
 long bs_hb = bs_inst ? ((long (*)(id, SEL))objc_msgSend)(bs_inst, sel_registerName("homeButtonType")) : -1;
 long long sbfv = sbf ? sbf() : -1;
 long long sbfh = sbf_home ? sbf_home() : -1;
 long long sbh_st = sbh_scr ? sbh_scr() : -1;
 int sbh_has = (sbh_hh && sbh_st >= 0) ? (sbh_hh(sbh_st) ? 1 : 0) : -1;
 int has_ap = objc_getClass("SBSystemApertureController") != NULL ? 1 : 0;
 say("MEIZU DI: state MGHB=%d BSHomeBtn=%ld SBFHomeBtn=%lld SBFSubtype=%lld SBHScreen=%lld SBHHasHome=%d ApertureClass=%d want=%ld di-y=%.1f",
     mg_hb, bs_hb, sbfh, sbfv, sbh_st, sbh_has, has_ap, meizu_dynamic_island_subtype(), meizu_di_y_offset());
}
static void *(*renderer_original)(void *);
static unsigned renderer_failed;
static void *renderer(void *server){
 if(renderer_failed)return NULL;
 void *result=renderer_original(server);
 if(!result){renderer_failed=1;event(4);fprintf(stderr,"MEIZU UI: accelerated context unavailable; preserving CoreAnimation software fallback\n");}
 return result;
}
static void (*setup_original)(id,SEL,long);
static void activation(id self,__unused SEL cmd){*(int*)((char*)self+8)=2;}
static void setup(id self,SEL cmd,__unused long reason){setup_original(self,cmd,0);}
static Method checked_method(const char *cls,const char *sel,uintptr_t expected){
 Class c=objc_getClass(cls);Method m=c?class_getInstanceMethod(c,sel_registerName(sel)):NULL;
 return m && (uintptr_t)method_getImplementation(m)==expected+slide?m:NULL;
}
static id (*provider_original)(id,SEL);
static id cache_path(id self,SEL cmd){(void)self;(void)cmd;static CFURLRef url;if(!url)url=CFURLCreateWithFileSystemPath(NULL,CFSTR("/var/mobile/Library/Caches"),kCFURLPOSIXPathStyle,true);return (id)url;}
static id provider(id self,SEL cmd){
 id result=provider_original(self,cmd);
 if(result){Class c=object_getClass(result);Method m=class_getInstanceMethod(c,sel_registerName("cachesPath"));if(m){class_addMethod(c,sel_registerName("cachesPath"),(IMP)cache_path,method_getTypeEncoding(m));method_setImplementation(class_getInstanceMethod(c,sel_registerName("cachesPath")),(IMP)cache_path);event(31);}}
 return result;
}
static BOOL personas(__unused id self,__unused SEL cmd){return NO;}
/* UniXNU's --no-auto-dim seed is useful on boards without wake keys. On
 * Meizu, real wake keys work: remove only an enabled debug override, leaving
 * the user's Auto-Lock interval and application idle assertions untouched. */
static void restore_auto_lock_policy(void){
 const CFStringRef keys[]={CFSTR("SBDisableAutoDim"),CFSTR("SBDontDimOrLockOnAC"),CFSTR("SBDisableIdleSleep")};
 unsigned changed=0;
 for(unsigned i=0;i<sizeof(keys)/sizeof(keys[0]);i++){
  Boolean valid=false;
  Boolean enabled=CFPreferencesGetAppBooleanValue(keys[i],kCFPreferencesCurrentApplication,&valid);
  say("MEIZU IDLE: debug-override=%u valid=%u enabled=%u",i,(unsigned)valid,(unsigned)enabled);
  if(valid && enabled){CFPreferencesSetAppValue(keys[i],kCFBooleanFalse,kCFPreferencesCurrentApplication);changed++;}
 }
 if(changed)CFPreferencesAppSynchronize(kCFPreferencesCurrentApplication);
 say("MEIZU IDLE: cleared=%u; system Auto-Lock interval retained",changed);
}
static void (*idle_update_original)(id,SEL,id);
static id idle_coordinator;
static void idle_state(const char *tag){
 if(!idle_coordinator)return;
 SEL describe=sel_registerName("_stateCaptureDescription");
 if(class_getInstanceMethod(object_getClass(idle_coordinator),describe)){
  id state=((id(*)(id,SEL))objc_msgSend)(idle_coordinator,describe);
  say_cf(tag,(CFTypeRef)state);
 }
}
/* Name the Objective-C method whose code contains address a (nearest IMP below it). */
static void symbolize(uintptr_t a,char *out,size_t cap){
 unsigned nc=0;Class *list=objc_copyClassList(&nc);uintptr_t best=0;char name[160]="?";
 for(unsigned i=0;list && i<nc;i++){
  for(int meta=0;meta<2;meta++){
   Class c=meta?object_getClass(list[i]):list[i];unsigned n=0;Method *ms=class_copyMethodList(c,&n);
   for(unsigned j=0;j<n;j++){
    uintptr_t imp=(uintptr_t)method_getImplementation(ms[j]);
    if(imp<=a && a-imp<0x3000 && imp>best){best=imp;snprintf(name,sizeof name,"%c[%s %s]",meta?'+':'-',class_getName(list[i]),sel_getName(method_getName(ms[j])));}
   }
   free(ms);
  }
 }
 free(list);
 snprintf(out,cap,"%s+0x%lx",name,best?(unsigned long)(a-best):0ul);
}
static void idle_backtrace(unsigned update){
 void *frames[14];int n=backtrace(frames,14);
 for(int i=0;i<n;i++){char sym[240];symbolize((uintptr_t)frames[i],sym,sizeof sym);say("MEIZU IDLE: bt%u #%d %.200s",update,i,sym);}
}
static unsigned idle_total;
static void idle_update(id self,SEL cmd,id reason){
 idle_update_original(self,cmd,reason);
 if(!idle_coordinator)idle_coordinator=(id)CFRetain((CFTypeRef)self);
 unsigned total=++idle_total;
 if(total<=6){
  say("MEIZU IDLE: policy update %u",total);
  say_cf("MEIZU IDLE: reason ",(CFTypeRef)reason);
  idle_state("MEIZU IDLE: state ");
 }
 if(total==25||total==60)idle_backtrace(total);
}
/* D181 serial log: every ~1 s, -[SBTelephonyManager updateSpringBoard] calls -[SBIdleTimerGlobalCoordinator resetIdleTimerForReason:]
 * (backtrace frames 0..3), so the 30 s Auto-Lock timer never expires. This device has no telephony stack. Skip only the idle-timer
 * reset made from inside that method; all other resets (touch, keys, apps) and the rest of updateSpringBoard are unchanged. */
static void (*reset_original)(id,SEL,id);
static void (*tel_original)(id,SEL);
static int in_telephony;
static unsigned telephony_skipped,other_resets;
static void reset_hook(id self,SEL cmd,id reason){
 if(in_telephony){telephony_skipped++;return;}
 other_resets++;
 if(other_resets<=3)idle_backtrace(1000+other_resets);
 reset_original(self,cmd,reason);
}
static void tel_hook(id self,SEL cmd){in_telephony++;tel_original(self,cmd);in_telephony--;}
static void install_telephony_guard(void){
 Class ic=objc_getClass("SBIdleTimerGlobalCoordinator"),tc=objc_getClass("SBTelephonyManager");
 Method r=ic?class_getInstanceMethod(ic,sel_registerName("resetIdleTimerForReason:")):NULL;
 Method t=tc?class_getInstanceMethod(tc,sel_registerName("updateSpringBoard")):NULL;
 if(r && t && method_getNumberOfArguments(r)==3 && method_getNumberOfArguments(t)==2){
  reset_original=(void(*)(id,SEL,id))method_setImplementation(r,(IMP)reset_hook);
  tel_original=(void(*)(id,SEL))method_setImplementation(t,(IMP)tel_hook);
  say("MEIZU IDLE: telephony idle-reset guard installed");
 }else say("MEIZU IDLE: telephony guard not installed (r=%d t=%d)",r!=NULL,t!=NULL);
}
/* iOS "Tap to Wake" (Settings > Accessibility > Touch): the kernel wakes the display on a touch while it is off only when this is on.
 * The preference name is not assumed: the first boolean key of com.apple.Accessibility whose name contains "taptowake" is used,
 * and every key with "wake" in its name is logged when it changes. */
static void tap_wake_poll(void){
 static int last=-2;static char sig[600];
 CFStringRef dom=CFSTR("com.apple.Accessibility");
 CFPreferencesAppSynchronize(dom);
 CFArrayRef keys=CFPreferencesCopyKeyList(dom,kCFPreferencesCurrentUser,kCFPreferencesAnyHost);
 int val=-1;char now[600];now[0]=0;
 for(CFIndex i=0;keys && i<CFArrayGetCount(keys);i++){
  CFStringRef k=(CFStringRef)CFArrayGetValueAtIndex(keys,i);
  if(CFStringFindWithOptions(k,CFSTR("wake"),CFRangeMake(0,CFStringGetLength(k)),kCFCompareCaseInsensitive,NULL)){
   CFTypeRef v=CFPreferencesCopyAppValue(k,dom);char kb[100]="?",vb[100]="?";
   CFStringGetCString(k,kb,sizeof kb,kCFStringEncodingUTF8);
   if(v){CFStringRef d=CFCopyDescription(v);if(d){CFStringGetCString(d,vb,sizeof vb,kCFStringEncodingUTF8);CFRelease(d);}}
   for(char *c=vb;*c;c++)if(*c=='\n')*c=' ';
   size_t n=strlen(now);snprintf(now+n,sizeof now-n,"%s=%s; ",kb,vb);
   if(val<0 && v && CFGetTypeID(v)==CFBooleanGetTypeID() && CFStringFindWithOptions(k,CFSTR("taptowake"),CFRangeMake(0,CFStringGetLength(k)),kCFCompareCaseInsensitive,NULL))val=CFBooleanGetValue((CFBooleanRef)v)?1:0;
   if(v)CFRelease(v);
  }
 }
 if(keys)CFRelease(keys);
 if(strcmp(sig,now)){strlcpy(sig,now,sizeof sig);say("MEIZU TAP: wake preferences: %s",now[0]?now:"(none)");}
 if(val!=last){last=val;int on=val!=0; /* no preference yet: on, as the iPhone default (Settings has no switch here without the Tap to Wake capability) */
 sysctlbyname("kern.meizu_tap_wake",NULL,NULL,&on,sizeof on);say("MEIZU TAP: Tap to Wake=%d (preference %s)",on,val<0?"not found, default on":"found");}
}
static void gestalt_probe(void){
 typedef Boolean (*mgbool)(CFStringRef,Boolean *);
 typedef CFTypeRef (*mgcopy)(CFStringRef);
 mgcopy copy=(mgcopy)dlsym(RTLD_DEFAULT,"MGCopyAnswer");
 const char *keys[]={"SBSupportTapToWake","tap-to-wake","SupportsTapToWake","DeviceClass","ProductType","HWModelStr","RaiseToWake","supports-raise-to-wake"};
 for(unsigned i=0;copy && i<sizeof keys/sizeof keys[0];i++){
  CFStringRef k=CFStringCreateWithCString(NULL,keys[i],kCFStringEncodingUTF8);CFTypeRef v=copy(k);
  char b[100]="(null)";if(v){CFStringRef d=CFCopyDescription(v);if(d){CFStringGetCString(d,b,sizeof b,kCFStringEncodingUTF8);CFRelease(d);}CFRelease(v);}
  for(char *c=b;*c;c++)if(*c=='\n')*c=' ';
  say("MEIZU TAP: MobileGestalt %s = %s",keys[i],b);CFRelease(k);
 }
 if(!copy)say("MEIZU TAP: MGCopyAnswer not found");
}
/* network diagnostics from inside SpringBoard, which has the system's service connections (a process started before launchd has none): name
 * resolution, reachability and the network configuration's own view */
#include <netdb.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <unistd.h>
typedef const void *SCRef;
static void net_diag_dump(CFTypeRef (*copy)(SCRef,CFStringRef),SCRef store,const char *k){
 CFStringRef ks=CFStringCreateWithCString(NULL,k,kCFStringEncodingUTF8);CFTypeRef v=copy(store,ks);char tag[160];snprintf(tag,sizeof tag,"MEIZU NET: %s = ",k);say_cf(tag,v);if(v)CFRelease(v);CFRelease(ks);
}

#include <sys/sysctl.h>
static void net_diag_procs(void){
 int mib[4]={CTL_KERN,KERN_PROC,KERN_PROC_ALL,0};size_t len=0;
 if(sysctl(mib,3,NULL,&len,NULL,0)||!len){say("MEIZU NET: proc list unavailable");return;}
 struct kinfo_proc *kp=malloc(len*2);if(!kp)return;len*=2;
 if(sysctl(mib,3,kp,&len,NULL,0)){free(kp);return;}
 char out[400]="";unsigned n=len/sizeof *kp;
 for(unsigned i=0;i<n;i++){const char *c=kp[i].kp_proc.p_comm;
  if(strstr(c,"configd")||strstr(c,"mDNS")||strstr(c,"wifid")||strstr(c,"ipconfig")||strstr(c,"wpa_")||strstr(c,"discoveryd")||strstr(c,"symptoms")||strstr(c,"networkd")||strstr(c,"nesessionmanager")){
   size_t m=strlen(out);if(m<sizeof out-30)snprintf(out+m,sizeof out-m,"%s(%d) ",c,kp[i].kp_proc.p_pid);}}
 say("MEIZU NET: procs of interest (%u total): %s",n,out);free(kp);
}

#include <net/if.h>
__attribute__((unused)) static void net_diag_assert(void *h){
 typedef void *(*fCreate)(void);
 typedef CFArrayRef (*fInfo)(void *,CFStringRef);
 typedef CFArrayRef (*fNames)(void *);
 typedef uint32_t (*fRank)(CFTypeRef);
 typedef int (*fPid)(CFTypeRef);
 typedef CFStringRef (*fName)(CFTypeRef);
 fCreate cr=h?(fCreate)dlsym(h,"IPMonitorControlCreate"):NULL;
 fInfo info=h?(fInfo)dlsym(h,"IPMonitorControlCopyInterfaceRankAssertionInfo"):NULL;
 fNames names=h?(fNames)dlsym(h,"IPMonitorControlCopyInterfaceRankAssertionInterfaceNames"):NULL;
 fRank rk=h?(fRank)dlsym(h,"InterfaceRankAssertionInfoGetPrimaryRank"):NULL;
 fPid pid=h?(fPid)dlsym(h,"InterfaceRankAssertionInfoGetProcessID"):NULL;
 fName pn=h?(fName)dlsym(h,"InterfaceRankAssertionInfoGetProcessName"):NULL;
 say("MEIZU NET: en0 ifindex %u; IPMonitorControl api: create %d info %d names %d rank %d pid %d name %d",if_nametoindex("en0"),cr!=NULL,info!=NULL,names!=NULL,rk!=NULL,pid!=NULL,pn!=NULL);
 if(!cr||!info)return;
 void *ctl=cr();if(!ctl){say("MEIZU NET: IPMonitorControlCreate returned NULL");return;}
 if(names){CFArrayRef nm=names(ctl);say("MEIZU NET: interfaces with rank assertions: %ld",nm?(long)CFArrayGetCount(nm):-1L);
  for(CFIndex i=0;nm&&i<CFArrayGetCount(nm);i++){char b[40]="?";CFStringGetCString((CFStringRef)CFArrayGetValueAtIndex(nm,i),b,sizeof b,kCFStringEncodingUTF8);say("MEIZU NET:  asserted interface %s",b);}
  if(nm)CFRelease(nm);}
 CFArrayRef a=info(ctl,CFSTR("en0"));
 say("MEIZU NET: en0 rank assertions: %ld",a?(long)CFArrayGetCount(a):-1L);
 for(CFIndex i=0;a&&i<CFArrayGetCount(a);i++){CFTypeRef e=CFArrayGetValueAtIndex(a,i);char nb[80]="?";
  if(pn){CFStringRef n=pn(e);if(n)CFStringGetCString(n,nb,sizeof nb,kCFStringEncodingUTF8);}
  say("MEIZU NET:  assertion by %s pid %d rank %u (0 default 1 first 2 last 3 never 4 scoped)",nb,pid?pid(e):-1,rk?rk(e):99);}
 if(a)CFRelease(a);
}

/* D216: ask for a name three ways, to see where the lookup stops: libresolv (sends its own packets from this process using the dnsinfo configuration)
 * and the DNS-SD service (mDNSResponder) with its error code; getaddrinfo is already tried by the rounds. The D215 walk through the dnsinfo structure crashed SpringBoard (wrong layout), so it is gone. */
typedef struct { void *p; } sd_ref_box;
static void net_diag_sd_cb(void *ref,uint32_t flags,uint32_t ifx,int32_t err,const char *host,const struct sockaddr *sa,uint32_t ttl,void *ctx){
 (void)ref;(void)ctx;char ip[48]="-";if(sa&&sa->sa_family==AF_INET)inet_ntop(AF_INET,&((const struct sockaddr_in *)sa)->sin_addr,ip,sizeof ip);
 say("MEIZU NET: dns-sd answer: flags 0x%x if %u err %d host %s addr %s ttl %u",flags,ifx,err,host?host:"?",ip,ttl);
}
static void net_diag_names(const char *name){
 int (*rq)(const char *,int,int,unsigned char *,int)=(int (*)(const char *,int,int,unsigned char *,int))dlsym(RTLD_DEFAULT,"res_9_query");
 if(!rq)rq=(int (*)(const char *,int,int,unsigned char *,int))dlsym(RTLD_DEFAULT,"res_query");
 if(rq){unsigned char buf[512];struct timespec a,b;clock_gettime(CLOCK_MONOTONIC,&a);int n=rq(name,1,1,buf,sizeof buf);clock_gettime(CLOCK_MONOTONIC,&b);
  say("MEIZU NET: res_query %s -> %d bytes (%.0f ms)%s",name,n,(b.tv_sec-a.tv_sec)*1e3+(b.tv_nsec-a.tv_nsec)/1e6,n>=4?"":" failed");}
 else say("MEIZU NET: res_query not found");
 int32_t (*get)(void **,uint32_t,uint32_t,uint32_t,const char *,void *,void *)=(int32_t (*)(void **,uint32_t,uint32_t,uint32_t,const char *,void *,void *))dlsym(RTLD_DEFAULT,"DNSServiceGetAddrInfo");
 int (*fd)(void *)=(int (*)(void *))dlsym(RTLD_DEFAULT,"DNSServiceRefSockFD");
 int32_t (*proc)(void *)=(int32_t (*)(void *))dlsym(RTLD_DEFAULT,"DNSServiceProcessResult");
 void (*dealloc)(void *)=(void (*)(void *))dlsym(RTLD_DEFAULT,"DNSServiceRefDeallocate");
 if(!get||!fd||!proc||!dealloc){say("MEIZU NET: dns-sd api missing (%d %d %d %d)",get!=NULL,fd!=NULL,proc!=NULL,dealloc!=NULL);return;}
 void *ref=NULL;int32_t e=get(&ref,0,0,1,name,(void *)net_diag_sd_cb,NULL);
 if(e){say("MEIZU NET: DNSServiceGetAddrInfo(%s) returned %d",name,e);return;}
 int sfd=fd(ref);fd_set rf;struct timeval tv={4,0};FD_ZERO(&rf);FD_SET(sfd,&rf);
 int r=select(sfd+1,&rf,NULL,NULL,&tv);
 if(r>0){int32_t pe=proc(ref);say("MEIZU NET: DNSServiceProcessResult(%s) -> %d",name,pe);}
 else say("MEIZU NET: dns-sd %s: no answer in 4 s (select %d)",name,r);
 dealloc(ref);
}
/* D219: the resolver configuration configd handed out (dnsinfo) as raw words, read in this process with vm_read_overwrite so a wrong guess about the layout
 * is an error code and not a crash (D215 crashed SpringBoard, D217 forked and got NULL because dnsinfo needs this process' mach ports) */
#include <mach/mach.h>
#include <mach/vm_map.h>
static int net_safe_read(uint64_t a,void *buf,size_t n){vm_size_t out=0;return a>0x10000&&vm_read_overwrite(mach_task_self(),(vm_address_t)a,n,(vm_address_t)buf,&out)==KERN_SUCCESS&&out==n;}
static void net_diag_dnsraw(void){
 void *(*cp)(void)=(void *(*)(void))dlsym(RTLD_DEFAULT,"dns_configuration_copy");
 if(!cp){say("MEIZU NET: dnsraw: dns_configuration_copy not found");return;}
 uint64_t c=(uint64_t)cp();if(!c){say("MEIZU NET: dnsraw: configuration is NULL");return;}
 uint64_t w[8];if(!net_safe_read(c,w,sizeof w)){say("MEIZU NET: dnsraw: configuration unreadable");return;}
 {uint64_t x[32];if(net_safe_read(c,x,sizeof x)){for(int q=0;q<32;q+=8)say("MEIZU NET: dnsraw: words[%d..] %llx %llx %llx %llx %llx %llx %llx %llx",q,x[q],x[q+1],x[q+2],x[q+3],x[q+4],x[q+5],x[q+6],x[q+7]);}}
 say("MEIZU NET: dnsraw: config words %llx %llx %llx %llx %llx %llx %llx %llx",w[0],w[1],w[2],w[3],w[4],w[5],w[6],w[7]);
 for(int pass=0;pass<2;pass++){
  const int32_t n=(int32_t)(pass?w[2]:w[0]);const uint64_t arr=pass?w[3]:w[1];
  if(n<=0||n>16){say("MEIZU NET: dnsraw: %s list count %d",pass?"scoped":"default",n);continue;}
  for(int i=0;i<n&&i<9;i++){
   uint64_t rp=0,r[8];
   if(!net_safe_read(arr+8*(uint64_t)i,&rp,8)||!net_safe_read(rp,r,sizeof r)){say("MEIZU NET: dnsraw: %s resolver %d unreadable",pass?"scoped":"default",i);continue;}
   char dom[48]="";if(r[0]>0x10000){size_t k=40;int ok=0;while(k>=8){if(net_safe_read(r[0],dom,k)){ok=1;break;}k-=8;}dom[ok?k:0]=0;for(char *q=dom;*q;q++)if(*q<32||*q>126)*q='?';}
   uint8_t sa[8]={0};uint64_t nsp=0,sap=0;if((int32_t)r[1]>0&&net_safe_read(r[2],&nsp,8)&&net_safe_read(nsp,&sap,8))net_safe_read(sap,sa,8);
   say("MEIZU NET: dnsraw: %s resolver %d words %llx %llx %llx %llx %llx %llx domain '%s' nameservers %d first sockaddr %02x %02x %02x %02x %02x %02x",pass?"scoped":"default",i,r[0],r[1],r[2],r[3],r[4],r[5],dom,(int)(int32_t)r[1],sa[0],sa[1],sa[2],sa[3],sa[4],sa[5]);
  }
 }
}

/* D220: what libresolv itself finds as name servers (it reads the same dnsinfo), through its public res_state layout */
static void net_diag_res(const char *when){
 int (*ini)(void *)=(int (*)(void *))dlsym(RTLD_DEFAULT,"res_9_ninit");
 if(!ini){say("MEIZU NET: res_ninit not found");return;}
 static uint64_t st[512];memset(st,0,sizeof st);int r=ini(st);
 const unsigned char *b=(const unsigned char *)st;int ns=*(const int *)(b+16);
 say("MEIZU NET: res_ninit(%s) -> %d, nscount %d, first server bytes %u.%u.%u.%u / %u.%u.%u.%u",when,r,ns,b[24],b[25],b[26],b[27],b[40],b[41],b[42],b[43]);
}
/* D220: IPMonitor never elects the Wi-Fi service (Global/IPv4 stays empty), so no default resolver reaches dnsinfo. These steps change the store one at a time, with the
 * result after each, to find the one that makes configd elect it: (0) drop the IPv6-only utun service, (1) give the Wi-Fi service the base key the utun one has,
 * (2) rewrite the Wi-Fi IPv4 entity so IPMonitor sees a change. They run once per boot, after the Wi-Fi IPv4 entity exists. */
static void net_diag_experiments(void *h,SCRef (*pCreate)(CFAllocatorRef,CFStringRef,void*,void*),CFTypeRef (*pValue)(SCRef,CFStringRef),CFArrayRef (*pKeys)(SCRef,CFStringRef),Boolean (*pSetVal)(SCRef,CFStringRef,CFPropertyListRef)){
 static int stage=3;   /* D222: the three store experiments of D220 gave no change; kept for reference, switched off */
 Boolean (*pRemove)(SCRef,CFStringRef)=h?dlsym(h,"SCDynamicStoreRemoveValue"):NULL;
 if(stage>=3||!pRemove||!pSetVal)return;
 SCRef st=pCreate(NULL,CFSTR("MeizuExp"),NULL,NULL);if(!st)return;
 CFTypeRef g4=pValue(st,CFSTR("State:/Network/Global/IPv4"));if(g4){CFRelease(g4);if(stage<3){say("MEIZU NET: experiment: Global/IPv4 exists now (stage %d)",stage);stage=3;}CFRelease((CFTypeRef)st);return;}
 CFArrayRef k4=pKeys(st,CFSTR("State:/Network/Service/[^/]+/IPv4"));
 if(!k4||CFArrayGetCount(k4)==0){if(k4)CFRelease(k4);CFRelease((CFTypeRef)st);return;}
 CFStringRef key4=(CFStringRef)CFArrayGetValueAtIndex(k4,0);
 CFArrayRef parts=CFStringCreateArrayBySeparatingStrings(NULL,key4,CFSTR("/"));CFStringRef sid=(parts&&CFArrayGetCount(parts)>3)?(CFStringRef)CFArrayGetValueAtIndex(parts,3):NULL;
 if(stage==0){
  CFArrayRef k6=pKeys(st,CFSTR("State:/Network/Service/[^/]+/IPv6"));
  for(CFIndex i=0;k6&&i<CFArrayGetCount(k6);i++){CFStringRef k=(CFStringRef)CFArrayGetValueAtIndex(k6,i);Boolean ok=pRemove(st,k);char kb[160]="?";CFStringGetCString(k,kb,sizeof kb,kCFStringEncodingUTF8);say("MEIZU NET: experiment 0: removed %s -> %d",kb,ok);}
  if(k6)CFRelease(k6);stage=1;
 }else if(stage==1&&sid){
  const void *ks[1]={CFSTR("InterfaceName")};const void *vs[1]={CFSTR("en0")};
  CFDictionaryRef d=CFDictionaryCreate(NULL,ks,vs,1,&kCFTypeDictionaryKeyCallBacks,&kCFTypeDictionaryValueCallBacks);
  CFStringRef bk=CFStringCreateWithFormat(NULL,NULL,CFSTR("State:/Network/Service/%@"),sid);Boolean ok=pSetVal(st,bk,d);say("MEIZU NET: experiment 1: wrote the Wi-Fi service base key -> %d",ok);CFRelease(bk);CFRelease(d);stage=2;
 }else if(stage==2){
  CFDictionaryRef v=(CFDictionaryRef)pValue(st,key4);
  if(v&&CFGetTypeID(v)==CFDictionaryGetTypeID()){CFMutableDictionaryRef m=CFDictionaryCreateMutableCopy(NULL,0,v);int one=1;CFNumberRef n=CFNumberCreate(NULL,kCFNumberIntType,&one);CFDictionarySetValue(m,CFSTR("MeizuTouch"),n);
   Boolean ok=pSetVal(st,key4,m);say("MEIZU NET: experiment 2: rewrote the Wi-Fi IPv4 entity -> %d",ok);CFRelease(n);CFRelease(m);}
  if(v)CFRelease(v);stage=3;
 }
 if(parts)CFRelease(parts);CFRelease(k4);
 sleep(4);
 CFTypeRef g=pValue(st,CFSTR("State:/Network/Global/IPv4"));net_diag_dump(pValue,st,"State:/Network/Global/IPv4");net_diag_dump(pValue,st,"State:/Network/Global/DNS");if(g)CFRelease(g);
 net_diag_res("after experiment");
 {struct addrinfo hints,*res=NULL;memset(&hints,0,sizeof hints);hints.ai_family=AF_INET;hints.ai_socktype=SOCK_STREAM;int gi=getaddrinfo("bing.com","80",&hints,&res);say("MEIZU NET: experiment: getaddrinfo bing.com -> %s",gi?gai_strerror(gi):"OK");if(res)freeaddrinfo(res);}
 CFRelease((CFTypeRef)st);
}

/* D221: a minute passes between the DHCP address and its publication; the IPv6 router solicitations get no answer first. Setup IPv6 of the Wi-Fi service is set to
 * link-local only, once, as soon as the Setup service exists, to see whether the IPv4 publication then comes within seconds. */
static void net_diag_ipv6_off(void *h,SCRef (*pCreate)(CFAllocatorRef,CFStringRef,void*,void*),CFArrayRef (*pKeys)(SCRef,CFStringRef),Boolean (*pSetVal)(SCRef,CFStringRef,CFPropertyListRef)){
 static int done;if(done||!pCreate||!pKeys||!pSetVal)return;(void)h;
 SCRef st=pCreate(NULL,CFSTR("MeizuV6"),NULL,NULL);if(!st)return;
 CFArrayRef k=pKeys(st,CFSTR("Setup:/Network/Service/[^/]+/IPv4"));
 if(k&&CFArrayGetCount(k)>0){
  CFStringRef key=(CFStringRef)CFArrayGetValueAtIndex(k,0);CFArrayRef parts=CFStringCreateArrayBySeparatingStrings(NULL,key,CFSTR("/"));
  if(parts&&CFArrayGetCount(parts)>3){CFStringRef sid=(CFStringRef)CFArrayGetValueAtIndex(parts,3);
   const void *ks[1]={CFSTR("ConfigMethod")};const void *vs[1]={CFSTR("LinkLocal")};
   CFDictionaryRef d=CFDictionaryCreate(NULL,ks,vs,1,&kCFTypeDictionaryKeyCallBacks,&kCFTypeDictionaryValueCallBacks);
   CFStringRef nk=CFStringCreateWithFormat(NULL,NULL,CFSTR("Setup:/Network/Service/%@/IPv6"),sid);
   Boolean ok=pSetVal(st,nk,d);say("MEIZU NET: D221 Setup IPv6 of the Wi-Fi service set to LinkLocal -> %d",ok);done=1;CFRelease(nk);CFRelease(d);}
  if(parts)CFRelease(parts);}
 if(k)CFRelease(k);CFRelease((CFTypeRef)st);
}
static void *net_diag_thread(void *arg){
 (void)arg;sleep(75);
 void *h=dlopen("/System/Library/Frameworks/SystemConfiguration.framework/SystemConfiguration",RTLD_NOW);
 SCRef (*pCreate)(CFAllocatorRef,CFStringRef,void*,void*)=h?dlsym(h,"SCDynamicStoreCreate"):NULL;
 CFTypeRef (*pValue)(SCRef,CFStringRef)=h?dlsym(h,"SCDynamicStoreCopyValue"):NULL;
 Boolean (*pSetVal)(SCRef,CFStringRef,CFPropertyListRef)=h?dlsym(h,"SCDynamicStoreSetValue"):NULL;
 CFArrayRef (*pKeys)(SCRef,CFStringRef)=h?dlsym(h,"SCDynamicStoreCopyKeyList"):NULL;
 SCRef (*pReachName)(CFAllocatorRef,const char*)=h?dlsym(h,"SCNetworkReachabilityCreateWithName"):NULL;
 Boolean (*pReachFlags)(SCRef,uint32_t*)=h?dlsym(h,"SCNetworkReachabilityGetFlags"):NULL;
 SCRef (*pIfCreate)(CFAllocatorRef,CFStringRef,uint32_t)=h?dlsym(h,"_SCNetworkInterfaceCreateWithBSDName"):NULL;
 uint32_t (*pGetRank)(SCRef)=h?dlsym(h,"SCNetworkInterfaceGetPrimaryRank"):NULL;
 Boolean (*pSetRank)(SCRef,uint32_t)=h?dlsym(h,"SCNetworkInterfaceSetPrimaryRank"):NULL;
 CFStringRef (*pIfType)(SCRef)=h?dlsym(h,"SCNetworkInterfaceGetInterfaceType"):NULL;
 say("MEIZU NET: diagnostics start (store %d, reach %d)",pCreate&&pValue&&pKeys,pReachName&&pReachFlags);
 say("MEIZU NET: rank api: create %d get %d set %d",pIfCreate!=NULL,pGetRank!=NULL,pSetRank!=NULL);
 for(unsigned round=0;round<40;round++){
  net_diag_ipv6_off(h,pCreate,pKeys,pSetVal);
  struct addrinfo hints,*res=NULL;memset(&hints,0,sizeof hints);hints.ai_family=AF_INET;hints.ai_socktype=SOCK_STREAM;
  struct timespec a,b;clock_gettime(CLOCK_MONOTONIC,&a);int g=getaddrinfo("captive.apple.com","80",&hints,&res);clock_gettime(CLOCK_MONOTONIC,&b);
  double ms=(b.tv_sec-a.tv_sec)*1e3+(b.tv_nsec-a.tv_nsec)/1e6;
  if(g||!res)say("MEIZU NET: round %u getaddrinfo captive.apple.com failed: %s (%.0f ms)",round,gai_strerror(g),ms);
  else{char ip[20];inet_ntop(AF_INET,&((struct sockaddr_in*)res->ai_addr)->sin_addr,ip,sizeof ip);say("MEIZU NET: round %u getaddrinfo captive.apple.com -> %s (%.0f ms)",round,ip,ms);freeaddrinfo(res);}
  if(pIfCreate&&pGetRank){
   SCRef itf=pIfCreate(NULL,CFSTR("en0"),0);
   if(itf){uint32_t rk=pGetRank(itf);char tb[40]="?";if(pIfType){CFStringRef t=pIfType(itf);if(t)CFStringGetCString(t,tb,sizeof tb,kCFStringEncodingUTF8);}
    say("MEIZU NET: en0 primary rank %u (0 default 1 first 2 last 3 never 4 scoped), interface type %s",rk,tb);
    if(rk!=0&&pSetRank){Boolean ok=pSetRank(itf,0);say("MEIZU NET: en0 primary rank set to default -> %d",ok);}
    CFRelease((CFTypeRef)itf);}
   else say("MEIZU NET: no SCNetworkInterface for en0");
  }
  if(pReachName&&pReachFlags){SCRef r=pReachName(NULL,"captive.apple.com");uint32_t fl=0;Boolean ok=r?pReachFlags(r,&fl):0;say("MEIZU NET: reachability of captive.apple.com: ok %d flags 0x%x",ok,fl);if(r)CFRelease((CFTypeRef)r);}
  if(pCreate&&pValue&&pKeys&&(round%4==0)){
   SCRef st=pCreate(NULL,CFSTR("MeizuNet"),NULL,NULL);
   if(st){
    net_diag_dump(pValue,st,"State:/Network/Global/IPv4");net_diag_dump(pValue,st,"State:/Network/Global/DNS");
    net_diag_procs();
    net_diag_names("captive.apple.com");net_diag_names("bing.com");
    net_diag_res("periodic");
    if(round%8==0)net_diag_dnsraw();
    {CFArrayRef ak=pKeys(st,CFSTR("State:/Network/Service/.*"));say("MEIZU NET: %ld State service keys",ak?(long)CFArrayGetCount(ak):-1L);
     for(CFIndex i=0;ak&&i<CFArrayGetCount(ak)&&i<10;i++){char kb[200];if(CFStringGetCString((CFStringRef)CFArrayGetValueAtIndex(ak,i),kb,sizeof kb,kCFStringEncodingUTF8))say("MEIZU NET: svc key %s",kb);}
     if(ak)CFRelease(ak);}
    {CFTypeRef g4=pValue(st,CFSTR("State:/Network/Global/IPv4"));
     if(!g4&&pSetVal&&round>=100){ /* fallback: no primary service was elected; publish it ourselves */
      CFArrayRef sk=pKeys(st,CFSTR("State:/Network/Service/[^/]+/IPv4"));
      if(sk&&CFArrayGetCount(sk)>0){
       CFStringRef key=(CFStringRef)CFArrayGetValueAtIndex(sk,0);CFDictionaryRef sd=(CFDictionaryRef)pValue(st,key);
       if(sd&&CFGetTypeID(sd)==CFDictionaryGetTypeID()){
        CFStringRef sid=NULL;CFArrayRef parts=CFStringCreateArrayBySeparatingStrings(NULL,key,CFSTR("/"));if(parts&&CFArrayGetCount(parts)>3)sid=(CFStringRef)CFArrayGetValueAtIndex(parts,3);
        CFTypeRef rt=CFDictionaryGetValue(sd,CFSTR("Router"));
        if(sid&&rt){
         const void *k1[3]={CFSTR("PrimaryInterface"),CFSTR("PrimaryService"),CFSTR("Router")};const void *v1[3]={CFSTR("en0"),sid,rt};
         CFDictionaryRef gd=CFDictionaryCreate(NULL,k1,v1,3,&kCFTypeDictionaryKeyCallBacks,&kCFTypeDictionaryValueCallBacks);
         Boolean ok=pSetVal(st,CFSTR("State:/Network/Global/IPv4"),gd);say("MEIZU NET: fallback wrote Global/IPv4 -> %d",ok);CFRelease(gd);
         CFStringRef dk=CFStringCreateWithFormat(NULL,NULL,CFSTR("State:/Network/Service/%@/DNS"),sid);CFTypeRef dv=pValue(st,dk);
         if(dv&&CFGetTypeID(dv)==CFDictionaryGetTypeID()){ok=pSetVal(st,CFSTR("State:/Network/Global/DNS"),dv);say("MEIZU NET: fallback wrote Global/DNS -> %d",ok);}
         if(dv)CFRelease(dv);CFRelease(dk);}
        if(parts)CFRelease(parts);}
       if(sd)CFRelease(sd);}
      if(sk)CFRelease(sk);}
     if(g4)CFRelease(g4);}
    net_diag_dump(pValue,st,"Setup:/Network/Global/IPv4");net_diag_dump(pValue,st,"State:/Network/Interface/en0/IPv4");
    {CFStringRef sp=CFSTR("Setup:/Network/Service/[^/]+(/(Interface|IPv4))?");CFArrayRef sk=pKeys(st,sp);say("MEIZU NET: %ld Setup service keys",sk?(long)CFArrayGetCount(sk):-1L);
     for(CFIndex i=0;sk&&i<CFArrayGetCount(sk)&&i<8;i++){char kb[200];if(CFStringGetCString((CFStringRef)CFArrayGetValueAtIndex(sk,i),kb,sizeof kb,kCFStringEncodingUTF8))net_diag_dump(pValue,st,kb);}
     if(sk)CFRelease(sk);}
    {CFStringRef sp=CFSTR("State:/Network/(Global|Interface)/.*");CFArrayRef sk=pKeys(st,sp);say("MEIZU NET: %ld State global/interface keys",sk?(long)CFArrayGetCount(sk):-1L);
     for(CFIndex i=0;sk&&i<CFArrayGetCount(sk)&&i<14;i++){char kb[200];if(CFStringGetCString((CFStringRef)CFArrayGetValueAtIndex(sk,i),kb,sizeof kb,kCFStringEncodingUTF8))say("MEIZU NET: key %s",kb);}
     if(sk)CFRelease(sk);}
    net_diag_dump(pValue,st,"State:/Network/Interface/en0/Link");net_diag_dump(pValue,st,"State:/Network/Interface/en0/AirPort");
    CFStringRef pat=CFSTR("State:/Network/Service/[^/]+/(IPv4|IPv6|DNS)");CFArrayRef keys=pKeys(st,pat);
    for(CFIndex i=0;keys&&i<CFArrayGetCount(keys)&&i<10;i++){char kb[200];if(CFStringGetCString((CFStringRef)CFArrayGetValueAtIndex(keys,i),kb,sizeof kb,kCFStringEncodingUTF8))net_diag_dump(pValue,st,kb);}
    if(keys)CFRelease(keys);CFRelease((CFTypeRef)st);
   }else say("MEIZU NET: no dynamic store");
  }
  if(pCreate&&pValue&&pKeys&&round>=2)net_diag_experiments(h,pCreate,pValue,pKeys,pSetVal);
  sleep(20);
 }
 return NULL;
}
/* D231: the serial "open settings|safari" command writes kern.meizu_ui_cmd; this thread (in SpringBoard) launches the app, so benchmarks need no icon coordinates. */
static void *open_thread(void *a){
 (void)a;typedef int (*launchfn)(CFStringRef,Boolean);
 launchfn launch=(launchfn)dlsym(RTLD_DEFAULT,"SBSLaunchApplicationWithIdentifier");
 say("MEIZU D231 open ready (SBSLaunchApplicationWithIdentifier %s)",launch?"found":"missing, using LSApplicationWorkspace");
 for(;;){
  usleep(100000);int v=0;size_t l=sizeof v;
  if(sysctlbyname("kern.meizu_ui_cmd",&v,&l,NULL,0)||!v)continue;
  int z=0;sysctlbyname("kern.meizu_ui_cmd",NULL,NULL,&z,sizeof z);
  const char *appid=v==1?"com.apple.Preferences":v==2?"com.apple.mobilesafari":NULL;if(!appid)continue;
  CFStringRef s=CFStringCreateWithCString(NULL,appid,kCFStringEncodingUTF8);int rc=-1;
  if(launch)rc=launch(s,0);
  else{Class w=objc_getClass("LSApplicationWorkspace");
   if(w){id ws=((id(*)(id,SEL))objc_msgSend)((id)w,sel_registerName("defaultWorkspace"));
    if(ws)rc=((BOOL(*)(id,SEL,id))objc_msgSend)(ws,sel_registerName("openApplicationWithBundleID:"),(id)s)?0:1;}}
  say("MEIZU OPEN: %s rc=%d",appid,rc);CFRelease(s);
 }
 return NULL;
}

/* D425: the launch images SplashBoard keeps (a black first screen on every app's first launch). Once 25 s after SpringBoard starts, every
 * cached launch image is decoded and summed on 27x58 pixels (brightest channel, mean, share of fully transparent pixels) and logged; a file that
 * is entirely transparent and black is an empty capture and is removed, so SplashBoard makes it again. Then every 60 s for 20 minutes the
 * images written since the last round are logged the same way (the ones made again). ImageIO and CoreGraphics are looked up at run time. */
#include <dirent.h>
#include <sys/stat.h>
#include <time.h>
#include <strings.h>
typedef struct {double x,y,w,h;} d425_rect;
static void *(*d425_src_url)(CFURLRef,CFDictionaryRef);
static void *(*d425_src_image)(void *,size_t,CFDictionaryRef);
static size_t (*d425_w)(void *),(*d425_h)(void *),(*d425_bpp)(void *);
static uint32_t (*d425_alpha)(void *);
static void *(*d425_rgb)(void);
static void *(*d425_ctx)(void *,size_t,size_t,size_t,size_t,void *,uint32_t);
static void (*d425_draw)(void *,d425_rect,void *);
static void d425_check(const char *path,const struct stat *st,int *logged,int *removed){
 size_t pl=strlen(path);const char *shortp=path+(pl>110?pl-110:0);
 CFURLRef url=CFURLCreateFromFileSystemRepresentation(NULL,(const UInt8 *)path,(CFIndex)pl,false);
 void *src=url?d425_src_url(url,NULL):NULL;if(url)CFRelease(url);
 void *img=src?d425_src_image(src,0,NULL):NULL;if(src)CFRelease(src);
 if(!img){if((*logged)++<120)say("MEIZU D425 launch image %s: %lld bytes, saved %ld, not decodable",shortp,(long long)st->st_size,(long)st->st_mtime);return;}
 enum{W=27,H=58};static uint8_t px[W*H*4];memset(px,0,sizeof px);
 void *cs=d425_rgb();void *c=cs?d425_ctx(px,W,H,8,W*4,cs,1u /* premultiplied last */):NULL;
 if(c){d425_rect r={0,0,W,H};d425_draw(c,r,img);CFRelease(c);}
 if(cs)CFRelease(cs);
 unsigned brightest=0,clear=0;unsigned long sum=0;
 for(unsigned i=0;i<W*H;i++){const uint8_t *p=px+4*i;for(unsigned k=0;k<3;k++)if(p[k]>brightest)brightest=p[k];if(!p[3])clear++;sum+=(p[0]+p[1]+p[2])/3u;}
 const size_t w=d425_w(img),h=d425_h(img),bpp=d425_bpp(img);const uint32_t ai=d425_alpha(img);CFRelease(img);
 const int empty=c && clear==W*H && !brightest;
 if((*logged)++<120)say("MEIZU D425 launch image %s: %zux%zu bpp %zu alpha %u, %lld bytes, saved %ld; brightest %u mean %lu clear %u%%%s",shortp,w,h,bpp,ai,
  (long long)st->st_size,(long)st->st_mtime,brightest,sum/(W*H),clear*100u/(W*H),c?"":" (no bitmap context)");
 if(empty && !unlink(path)){(*removed)++;say("MEIZU D425 launch image removed (fully transparent): %s",shortp);}
}
static void d425_walk(const char *dir,int depth,time_t since,int *n,int *logged,int *removed){
 DIR *d=opendir(dir);if(!d)return;
 struct dirent *e;
 while((e=readdir(d))){
  if(e->d_name[0]=='.')continue;
  char p[1024];snprintf(p,sizeof p,"%s/%s",dir,e->d_name);
  struct stat st;if(lstat(p,&st))continue;
  if(S_ISDIR(st.st_mode)){if(depth<6)d425_walk(p,depth+1,since,n,logged,removed);continue;}
  if(!S_ISREG(st.st_mode))continue;
  const char *x=strrchr(e->d_name,'.');if(!x)continue;
  if(strcasecmp(x,".ktx")&&strcasecmp(x,".png")&&strcasecmp(x,".jpeg")&&strcasecmp(x,".jpg")&&strcasecmp(x,".atx"))continue;
  (*n)++;if(st.st_mtime<since)continue;
  d425_check(p,&st,logged,removed);
 }
 closedir(d);
}
static void *d425_thread(void *a){
 (void)a;
 void *io=dlopen("/System/Library/Frameworks/ImageIO.framework/ImageIO",RTLD_NOW);
 void *cg=dlopen("/System/Library/Frameworks/CoreGraphics.framework/CoreGraphics",RTLD_NOW);
 if(io){d425_src_url=dlsym(io,"CGImageSourceCreateWithURL");d425_src_image=dlsym(io,"CGImageSourceCreateImageAtIndex");}
 if(cg){d425_w=dlsym(cg,"CGImageGetWidth");d425_h=dlsym(cg,"CGImageGetHeight");d425_bpp=dlsym(cg,"CGImageGetBitsPerPixel");d425_alpha=dlsym(cg,"CGImageGetAlphaInfo");
  d425_rgb=dlsym(cg,"CGColorSpaceCreateDeviceRGB");d425_ctx=dlsym(cg,"CGBitmapContextCreate");d425_draw=dlsym(cg,"CGContextDrawImage");}
 if(!d425_src_url||!d425_src_image||!d425_w||!d425_h||!d425_bpp||!d425_alpha||!d425_rgb||!d425_ctx||!d425_draw){say("MEIZU D425 launch image audit: ImageIO/CoreGraphics missing");return NULL;}
 sleep(25);
 time_t since=0;
 for(unsigned round=0;round<21;round++){
  const time_t began=time(NULL);int n=0,logged=0,removed=0;
  d425_walk("/private/var/mobile/Library/SplashBoard",0,since,&n,&logged,&removed);
  DIR *apps=opendir("/private/var/mobile/Containers/Data/Application");
  if(apps){struct dirent *e;while((e=readdir(apps))){if(e->d_name[0]=='.')continue;char p[512];snprintf(p,sizeof p,"/private/var/mobile/Containers/Data/Application/%s/Library/SplashBoard",e->d_name);d425_walk(p,0,since,&n,&logged,&removed);}closedir(apps);}
  if(!round || logged || removed)say("MEIZU D425 launch images round %u: %d files, %d checked, %d removed",round,n,logged,removed);
  since=began;sleep(60);
 }
 return NULL;
}
static void d425_start(void){pthread_t t;if(!pthread_create(&t,NULL,d425_thread,NULL))pthread_detach(t);}
/* D428: why no launch image is made. SplashBoard's request path in SpringBoard, observed only: every call goes to the original. */
static unsigned d428_n;
#define D428_SAY(...) do{if(__sync_fetch_and_add(&d428_n,1)<160)say(__VA_ARGS__);}while(0)
static const char *d428_text(id o){if(!o)return "nil";id d=((id(*)(id,SEL))objc_msgSend)(o,sel_registerName("description"));const char *c=d?((const char*(*)(id,SEL))objc_msgSend)(d,sel_registerName("UTF8String")):NULL;return c?c:"?";}
static long d428_count(id o){return o?((long(*)(id,SEL))objc_msgSend)(o,sel_registerName("count")):0;}
static void (*d428_preheat0)(id,SEL,double);
static void d428_preheat(id self,SEL cmd,double timeout){D428_SAY("MEIZU D428 splash preheat timeout %d s",(int)timeout);d428_preheat0(self,cmd,timeout);}
static unsigned (*d428_generate0)(id,SEL,id,id*,id*);
static unsigned d428_generate(id self,SEL cmd,id context,id *info,id *error){
 id local=NULL;unsigned r=d428_generate0(self,cmd,context,info,error?error:&local);id e=error?*error:local;
 D428_SAY("MEIZU D428 splash generate -> context %u error %.150s",r,d428_text(e));return r;}
static void (*d428_capture0)(id,SEL,id,void*,BOOL,void*);
static void d428_capture(id self,SEL cmd,id apps,void *first,BOOL create,void *done){D428_SAY("MEIZU D428 splash capture for %ld apps",d428_count(apps));d428_capture0(self,cmd,apps,first,create,done);}
static id (*d428_requests0)(id,SEL,id,id);
static id d428_requests(id self,SEL cmd,id app,id compat){
 id r=d428_requests0(self,cmd,app,compat);
 id b=compat?((id(*)(id,SEL))objc_msgSend)(compat,sel_registerName("bundleIdentifier")):NULL;
 id l=compat?((id(*)(id,SEL))objc_msgSend)(compat,sel_registerName("launchInterfaces")):NULL;
 D428_SAY("MEIZU D428 splash requests %.80s: %ld, launch interfaces %ld",d428_text(b),d428_count(r),d428_count(l));return r;}
static BOOL (*d428_allows0)(id,SEL);
static BOOL d428_allows(id self,SEL cmd){BOOL r=d428_allows0(self,cmd);static unsigned n;if(n++<8)D428_SAY("MEIZU D428 splash allows saving %d",(int)r);return r;}
static id (*d428_fetch0)(id,SEL);
static id d428_fetch(id self,SEL cmd){id r=d428_fetch0(self,cmd);D428_SAY("MEIZU D428 splash fetch image %s",r?"made":"nil");return r;}
static void d428_hook(const char *cls,const char *sel,int meta,IMP imp,IMP *original){
 Class c=objc_getClass(cls);Method m=c?(meta?class_getClassMethod(c,sel_registerName(sel)):class_getInstanceMethod(c,sel_registerName(sel))):NULL;
 if(m)*original=method_setImplementation(m,imp);
 say("MEIZU D428 splash hook %s %s: %s",cls,sel,m?"set":"missing");}
static void d428_start(void){
 d428_hook("XBLaunchImageProviderClient","preheatServiceWithTimeout:",1,(IMP)d428_preheat,(IMP*)&d428_preheat0);
 d428_hook("XBLaunchImageProviderClient","generateImageWithContext:captureInfo:error:",0,(IMP)d428_generate,(IMP*)&d428_generate0);
 d428_hook("XBApplicationController","_captureOrUpdateLaunchImagesForApplications:firstImageIsReady:createCaptureInfo:completionWithCaptureInfo:",0,(IMP)d428_capture,(IMP*)&d428_capture0);
 d428_hook("XBApplicationController","_launchRequestsForApplication:withCompatibilityInfo:",0,(IMP)d428_requests,(IMP*)&d428_requests0);
 d428_hook("XBApplicationLaunchCompatibilityInfo","allowsSavingLaunchImages",0,(IMP)d428_allows,(IMP*)&d428_allows0);
 d428_hook("XBLaunchImageDataProvider","fetchImage",0,(IMP)d428_fetch,(IMP*)&d428_fetch0);
}
/* D429: SpringBoard never asks for launch images (D428: only the preheat). iOS makes them after a migration, which this system never has:
 * performPostMigrationLaunchImageGeneration does so for the system applications when the default XBCaptureLaunchImagesPostMigration is set. */
static id d429_controller;
static id (*d429_init0)(id,SEL,id,id,id,BOOL);
static id d429_init(id self,SEL cmd,id display,id apps,id requests,BOOL purge){
 id made=d429_init0(self,cmd,display,apps,requests,purge);
 if(made && !d429_controller){d429_controller=((id(*)(id,SEL))objc_msgSend)(made,sel_registerName("retain"));say("MEIZU D429 splash controller made");}
 return made;}
static void d429_generate(void *unused){(void)unused;
 if(!d429_controller){say("MEIZU D429 splash: no controller was made");return;}
 id defaults=((id(*)(id,SEL))objc_msgSend)((id)objc_getClass("NSUserDefaults"),sel_registerName("standardUserDefaults"));
 id key=((id(*)(id,SEL,const char*))objc_msgSend)((id)objc_getClass("NSString"),sel_registerName("stringWithUTF8String:"),"XBCaptureLaunchImagesPostMigration");
 ((void(*)(id,SEL,BOOL,id))objc_msgSend)(defaults,sel_registerName("setBool:forKey:"),1,key);
 say("MEIZU D429 splash: asking for the post-migration launch images");
 ((void(*)(id,SEL))objc_msgSend)(d429_controller,sel_registerName("performPostMigrationLaunchImageGeneration"));
 say("MEIZU D429 splash: asked");}
static void *d429_wait(void *unused){(void)unused;sleep(45);dispatch_async_f(dispatch_get_main_queue(),NULL,d429_generate);return NULL;}
static void d429_start(void){
 d428_hook("XBApplicationController","initWithMainDisplayConfiguration:applicationProvider:launchRequestProvider:configureCacheDelete:",0,(IMP)d429_init,(IMP*)&d429_init0);
 pthread_t t;if(!pthread_create(&t,NULL,d429_wait,NULL))pthread_detach(t);}
/* D432: whether SpringBoard receives touches: the beginning and end of each, with the window's class. Observed only. */
static void (*d432_send0)(id,SEL,id);
static void d432_send(id self,SEL cmd,id event){
 static unsigned n;
 if(event && ((long(*)(id,SEL))objc_msgSend)(event,sel_registerName("type"))==0){
  id all=((id(*)(id,SEL))objc_msgSend)(event,sel_registerName("allTouches"));
  id touch=all?((id(*)(id,SEL))objc_msgSend)(all,sel_registerName("anyObject")):NULL;
  long phase=touch?((long(*)(id,SEL))objc_msgSend)(touch,sel_registerName("phase")):-1;
  if((phase==0||phase==3||phase==4) && __sync_fetch_and_add(&n,1)<600){
   id view=((id(*)(id,SEL))objc_msgSend)(touch,sel_registerName("view"));
   say("MEIZU D432 app touch phase %ld window %s view %s",phase,object_getClassName(self),view?object_getClassName(view):"none");}}
 d432_send0(self,cmd,event);}
static void open_start(void){pthread_t t;if(!pthread_create(&t,NULL,open_thread,NULL))pthread_detach(t);}
typedef struct { double width, height; } MeizuSize;
typedef struct { double x, y; } MeizuPoint;
typedef struct { double x, y; MeizuSize size; } MeizuRect;
typedef struct { double top, left, bottom, right; } MeizuInsets;
typedef MeizuInsets (*MeizuControlCenterInsets)(id, SEL, MeizuSize, MeizuRect, MeizuInsets, long);

static Method checked_layout_method(const char *cls, const char *name, uintptr_t address,
    const char *encoding)
{
    Method method = checked_method(cls, name, address);
    return method && !strcmp(method_getTypeEncoding(method), encoding) ? method : NULL;
}

static MeizuControlCenterInsets status_bar_insets_original;
static MeizuControlCenterInsets slide_up_insets_original;

static MeizuInsets center_control_center_modules(MeizuInsets insets, MeizuSize content,
    MeizuRect bounds, MeizuInsets safe, long orientation)
{
    if ((orientation != 1 && orientation != 2) ||
        !__builtin_isfinite(bounds.size.width) || !__builtin_isfinite(bounds.size.height) ||
        !(content.width > 0 && bounds.size.width < bounds.size.height &&
          safe.left >= 0 && safe.right >= 0)) {
        return insets;
    }

    const double spare = bounds.size.width - safe.left - safe.right - content.width;
    if (spare > 0) {
        insets.left = safe.left + spare / 2;
        insets.right = safe.right + spare / 2;
    }
    return insets;
}

static MeizuInsets status_bar_insets(id self, SEL sel, MeizuSize content, MeizuRect bounds,
    MeizuInsets safe, long orientation)
{
    const MeizuInsets insets = status_bar_insets_original(self, sel, content, bounds, safe, orientation);
    return center_control_center_modules(insets, content, bounds, safe, orientation);
}

static MeizuInsets slide_up_insets(id self, SEL sel, MeizuSize content, MeizuRect bounds,
    MeizuInsets safe, long orientation)
{
    const MeizuInsets insets = slide_up_insets_original(self, sel, content, bounds, safe, orientation);
    return center_control_center_modules(insets, content, bounds, safe, orientation);
}

static void install_control_center_layout(void)
{
    const char *selector = "_edgeInsetsForContentSize:withinBounds:contentEdgeInsets:orientation:";
    const char *encoding = "{UIEdgeInsets=dddd}104@0:8{CGSize=dd}16"
        "{CGRect={CGPoint=dd}{CGSize=dd}}32{UIEdgeInsets=dddd}64q96";
    // Match the implementations and calling convention in the 20F66 shared cache.
    Method status = checked_method("CCUIOverlayStatusBarPresentationProvider", selector, 0x1c431e5e4ULL);
    Method slide_up = checked_method("CCUIOverlaySlideUpPresentationProvider", selector, 0x1c4321374ULL);
    if (!status || !slide_up || strcmp(method_getTypeEncoding(status), encoding) ||
        strcmp(method_getTypeEncoding(slide_up), encoding)) {
        return;
    }

    status_bar_insets_original = (MeizuControlCenterInsets)method_getImplementation(status);
    slide_up_insets_original = (MeizuControlCenterInsets)method_getImplementation(slide_up);
    method_setImplementation(status, (IMP)status_bar_insets);
    method_setImplementation(slide_up, (IMP)slide_up_insets);
    say("MEIZU UI: Control Center portrait layout installed");
}

static MeizuPoint (*volume_center_original)(id, SEL, long, MeizuSize, MeizuRect, _Bool);
static void (*volume_layout_original)(id, SEL);
static Ivar volume_slider, volume_label, volume_tracking;

static _Bool volume_hud_is_vertical(id self)
{
    return ((unsigned long (*)(id, SEL))objc_msgSend)(self, sel_registerName("axis")) == 2;
}

static MeizuPoint volume_center(id self, SEL sel, long state, MeizuSize size, MeizuRect bounds,
    _Bool use_spring)
{
    MeizuPoint center = volume_center_original(self, sel, state, size, bounds, use_spring);
    const MeizuPoint orig = center;
    const double offset = center.x - bounds.x;
    if (volume_hud_is_vertical(self) && bounds.size.height > bounds.size.width &&
        __builtin_isfinite(bounds.size.width) && offset < bounds.size.width / 2) {
        // Negative offsets place the hidden HUD just outside the opposite edge.
        center.x = bounds.x + bounds.size.width - offset;
        double target_y = bounds.y + bounds.size.height * meizu_volume_y_ratio();
        const double min_y = bounds.y + size.height * 0.5 + 32.0;
        const double max_y = bounds.y + bounds.size.height - size.height * 0.5 - 32.0;
        if (__builtin_isfinite(size.height) && min_y <= max_y) {
            if (target_y < min_y) target_y = min_y;
            if (target_y > max_y) target_y = max_y;
        }
        center.y = target_y;
        static unsigned logged;
        if (logged++ < 4) {
            say("MEIZU UI: volume center state=%ld orig=(%.1f,%.1f) -> new=(%.1f,%.1f) bounds=%.0fx%.0f size=%.0fx%.0f",
                state, orig.x, orig.y, center.x, center.y,
                bounds.size.width, bounds.size.height, size.width, size.height);
        }
    }
    return center;
}

static void volume_layout(id self, SEL sel)
{
    volume_layout_original(self, sel);
    if (!volume_hud_is_vertical(self)) {
        return;
    }

    id slider = object_getIvar(self, volume_slider);
    if (!slider) {
        return;
    }
    id (*object_message)(id, SEL) = (id (*)(id, SEL))objc_msgSend;
    MeizuRect (*rect_message)(id, SEL) = (MeizuRect (*)(id, SEL))objc_msgSend;
    MeizuPoint (*point_message)(id, SEL) = (MeizuPoint (*)(id, SEL))objc_msgSend;
    SEL superview = sel_registerName("superview");
    SEL center = sel_registerName("center");
    SEL frame = sel_registerName("frame");
    id parent = object_message(slider, superview);
    if (!parent) {
        return;
    }
    const MeizuRect bounds = rect_message(parent, sel_registerName("bounds"));
    const MeizuPoint slider_center = point_message(slider, center);
    if (slider_center.x <= bounds.x + bounds.size.width / 2) {
        return;
    }

    id tracking = object_getIvar(self, volume_tracking);
    if (tracking && tracking != slider && object_message(tracking, superview) == parent) {
        MeizuPoint hit_center = point_message(tracking, center);
        hit_center.x = slider_center.x;
        hit_center.y = slider_center.y;
        ((void (*)(id, SEL, MeizuPoint))objc_msgSend)(tracking, sel_registerName("setCenter:"), hit_center);
    }
    id label = object_getIvar(self, volume_label);
    if (label && object_message(label, superview) == parent) {
        const MeizuRect slider_frame = rect_message(slider, frame);
        MeizuRect label_frame = rect_message(label, frame);
        const double inside = slider_frame.x - label_frame.size.width - 10;
        int moved = 0;
        if (label_frame.x >= slider_frame.x && inside >= bounds.x) {
            label_frame.x = inside;
            moved = 1;
        }
        const double want_y = slider_frame.y + (slider_frame.size.height - label_frame.size.height) * 0.5;
        if (__builtin_isfinite(want_y) && __builtin_fabs(label_frame.y - want_y) > 2.0) {
            label_frame.y = want_y;
            moved = 1;
        }
        if (moved) {
            ((void (*)(id, SEL, MeizuRect))objc_msgSend)(label, sel_registerName("setFrame:"), label_frame);
        }
    }
}

static void install_volume_layout(void)
{
    const char *name = "SBElasticVolumeViewController";
    Method center = checked_layout_method(name, "centerForState:containerViewSize:bounds:useSpringData:",
        0x1c4ca3f48ULL, "{CGPoint=dd}76@0:8q16{CGSize=dd}24{CGRect={CGPoint=dd}{CGSize=dd}}40B72");
    Method layout = checked_layout_method(name, "viewWillLayoutSubviews", 0x1c4c9b970ULL, "v16@0:8");
    Method axis = checked_layout_method(name, "axis", 0x1c4c9db68ULL, "Q16@0:8");
    if (!center || !layout || !axis) {
        return;
    }
    Class cls = objc_getClass(name);
    volume_slider = class_getInstanceVariable(cls, "_sliderContainerView");
    volume_label = class_getInstanceVariable(cls, "_labelContainerView");
    volume_tracking = class_getInstanceVariable(cls, "_touchTrackingView");
    if (!volume_slider || !volume_label || !volume_tracking ||
        ivar_getTypeEncoding(volume_slider)[0] != '@' || ivar_getTypeEncoding(volume_label)[0] != '@' ||
        ivar_getTypeEncoding(volume_tracking)[0] != '@') {
        return;
    }
    volume_center_original = (MeizuPoint (*)(id, SEL, long, MeizuSize, MeizuRect, _Bool))method_getImplementation(center);
    volume_layout_original = (void (*)(id, SEL))method_getImplementation(layout);
    // Both implementations are inherited. Scope the overrides to the volume controller.
    class_replaceMethod(cls, method_getName(center), (IMP)volume_center, method_getTypeEncoding(center));
    class_replaceMethod(cls, method_getName(layout), (IMP)volume_layout, method_getTypeEncoding(layout));
    say("MEIZU UI: right-side volume layout installed (y-ratio=%.2f)", meizu_volume_y_ratio());
}

static id (*home_layout_original)(id, SEL, unsigned long, unsigned long);

static id home_layout(id self, SEL sel, unsigned long screen_type, unsigned long options)
{
    Class screen_class = objc_getClass("UIScreen");
    id screen = ((id (*)(Class, SEL))objc_msgSend)(screen_class, sel_registerName("mainScreen"));
    if (!screen) {
        return home_layout_original(self, sel, screen_type, options);
    }

    MeizuRect (*get_rect)(id, SEL) = (MeizuRect (*)(id, SEL))objc_msgSend;
    double (*get_scale)(id, SEL) = (double (*)(id, SEL))objc_msgSend;
    const MeizuRect reference = get_rect(screen, sel_registerName("_referenceBounds"));
    const MeizuRect native = get_rect(screen, sel_registerName("nativeBounds"));
    const double scale = get_scale(screen, sel_registerName("scale"));
    const double native_scale = get_scale(screen, sel_registerName("nativeScale"));
    const unsigned long original_type = screen_type;
    // Only substitute the standard iPhone X metrics for the zoomed profile
    // selected by the 20F66 classifier on this exact panel geometry.
    if ((screen_type == 4 || screen_type == 0) && reference.size.width == 360 && reference.size.height == 780 &&
        native.size.width == 1080 && native.size.height == 2340 && scale == 3 && native_scale == 3) {
        screen_type = 3;
    }
    static unsigned samples;
    if (samples++ < 4) {
        const MeizuRect bounds = get_rect(screen, sel_registerName("bounds"));
        say("MEIZU UI: home screen type %lu -> %lu bounds %.0fx%.0f ref %.0fx%.0f native %.0fx%.0f scale %.2f/%.2f",
            original_type, screen_type, bounds.size.width, bounds.size.height, reference.size.width,
            reference.size.height, native.size.width, native.size.height, scale, native_scale);
    }
    return home_layout_original(self, sel, screen_type, options);
}

static void install_home_layout(void)
{
    const char *rect = "{CGRect={CGPoint=dd}{CGSize=dd}}16@0:8";
    Method init = checked_layout_method("SBHDefaultIconListLayoutProvider", "initWithScreenType:layoutOptions:",
        0x1c455537cULL, "@32@0:8Q16Q24");
    if (!init || !checked_layout_method("UIScreen", "_referenceBounds", 0x188e778a4ULL, rect) ||
        !checked_layout_method("UIScreen", "bounds", 0x188edcdb0ULL, rect) ||
        !checked_layout_method("UIScreen", "nativeBounds", 0x1891d9458ULL, rect) ||
        !checked_layout_method("UIScreen", "scale", 0x188dbfebcULL, "d16@0:8") ||
        !checked_layout_method("UIScreen", "nativeScale", 0x189017bc4ULL, "d16@0:8")) {
        return;
    }
    home_layout_original = (id (*)(id, SEL, unsigned long, unsigned long))method_getImplementation(init);
    method_setImplementation(init, (IMP)home_layout);
}

static double (*status_base_font_original)(id, SEL);
static MeizuInsets (*status_expanded_insets_original)(id, SEL);

static double status_base_font(id self, SEL sel)
{
    const double size = status_base_font_original(self, sel);
    return size >= 10 && size <= 20 ? size + 1 : size;
}

static MeizuInsets status_expanded_insets(id self, SEL sel)
{
    MeizuInsets insets = status_expanded_insets_original(self, sel);
    if (insets.left >= 0 && insets.right >= 0 && insets.left <= 28 && insets.right <= 28) {
        insets.left += 3;
        insets.right += 3;
    }
    return insets;
}

static void install_status_layout(void)
{
    Class split = objc_getClass("_UIStatusBarVisualProvider_Split");
    SEL selector = sel_registerName("baseFontSize");
    Method method = split ? class_getClassMethod(split, selector) : NULL;
    if (method && (uintptr_t)method_getImplementation(method) == 0x189aabef0ULL + slide &&
        !strcmp(method_getTypeEncoding(method), "d16@0:8")) {
        status_base_font_original = (double (*)(id, SEL))method_getImplementation(method);
        method_setImplementation(method, (IMP)status_base_font);
    }
    Method insets = checked_layout_method("_UIStatusBarVisualProvider_Split1080",
        "expandedEdgeInsets", 0x189aac070ULL, "{NSDirectionalEdgeInsets=dddd}16@0:8");
    if (insets) {
        Class cls = objc_getClass("_UIStatusBarVisualProvider_Split1080");
        status_expanded_insets_original = (MeizuInsets (*)(id, SEL))method_getImplementation(insets);
        class_replaceMethod(cls, method_getName(insets), (IMP)status_expanded_insets,
            method_getTypeEncoding(insets));
    }
}

/* D447: a thread made in +load runs (dlopen, dlsym) beside the main thread's image initializers; the intermittent NSString
 * crash happens in that window. The main queue is first served after all of them. */
static void d447_late(void *unused)
{
    (void)unused;
    install_control_center_layout();
    install_volume_layout();
    open_start();
    d425_start();
    install_aperture_metrics_hook();
    probe_dynamic_island_state();
    say("MEIZU D447 late threads started");
}
static void net_diag_start(void){pthread_t t;if(!pthread_create(&t,NULL,net_diag_thread,NULL))pthread_detach(t);}
static void tap_wake_ticker(void){
 dispatch_after(dispatch_time(DISPATCH_TIME_NOW,2*NSEC_PER_SEC),dispatch_get_main_queue(),^{tap_wake_poll();tap_wake_ticker();});
}
static void idle_ticker(void){
 static unsigned ticks;
 dispatch_after(dispatch_time(DISPATCH_TIME_NOW,10*NSEC_PER_SEC),dispatch_get_main_queue(),^{
  if(ticks++<30){say("MEIZU IDLE: tick %u (10 s apart) resets-so-far=%u telephony-skipped=%u other-resets=%u",ticks,idle_total,telephony_skipped,other_resets);idle_state("MEIZU IDLE: tick-state ");idle_ticker();}
 });
}
static void observe_idle_policy(void){
 Class cls=objc_getClass("SBIdleTimerGlobalCoordinator");
 Method m=cls?class_getInstanceMethod(cls,sel_registerName("_updateIdleTimerForReason:")):NULL;
 if(m && method_getNumberOfArguments(m)==3){
  idle_update_original=(void(*)(id,SEL,id))method_setImplementation(m,(IMP)idle_update);
 }
}
/* Status-provider adaptation based on the MIT-licensed pinned reference
 * inject_sb.c. Keep the panel at 1080x2340 and allocate the real split class. */
static Class status_split;
static id status_alloc(id self,SEL cmd){(void)self;return ((id(*)(Class,SEL))objc_msgSend)(status_split,cmd);}
static id status_alloc_zone(id self,SEL cmd,void *zone){(void)self;return ((id(*)(Class,SEL,void*))objc_msgSend)(status_split,cmd,zone);}
static void status_provider(void){
 Class fallback=objc_getClass("_UIStatusBarVisualProvider_Fallback");
 Class split1080=objc_getClass("_UIStatusBarVisualProvider_Split1080");
 Class dyn_med=objc_getClass("_UIStatusBarVisualProvider_DynamicSplitMedium");
 Class dyn=objc_getClass("_UIStatusBarVisualProvider_DynamicSplit");
 const long want_di=meizu_dynamic_island_subtype();
 if(want_di>0){
  status_split=dyn_med ? dyn_med : (dyn ? dyn : split1080);
 }else{
  status_split=split1080;
 }
 if(!fallback || !status_split)return;
 if(status_split==split1080){
  install_status_layout();
 }else if(dyn){
  Method hm=class_getClassMethod(dyn,sel_registerName("height"));
  const char *henc=hm ? method_getTypeEncoding(hm) : NULL;
  if(hm && (uintptr_t)method_getImplementation(hm)==0x1899eff18ULL+slide && henc && !strcmp(henc,"d16@0:8")){
   dynamic_split_height_original=(double(*)(id,SEL))method_setImplementation(hm,(IMP)dynamic_split_height);
   say("MEIZU UI: hooked DynamicSplit height (di-y=%.1f)",meizu_di_y_offset());
  }
  Method sm=class_getInstanceMethod(dyn,sel_registerName("sensorAreaRect"));
  const char *senc=sm ? method_getTypeEncoding(sm) : NULL;
  if(sm && (uintptr_t)method_getImplementation(sm)==0x1899f00b4ULL+slide && senc && !strcmp(senc,"{CGRect={CGPoint=dd}{CGSize=dd}}16@0:8")){
   dynamic_split_sensor_rect_original=(MeizuCGRect(*)(id,SEL))method_setImplementation(sm,(IMP)dynamic_split_sensor_rect);
   say("MEIZU UI: hooked DynamicSplit sensorAreaRect");
  } else {
   say("MEIZU UI: DynamicSplit sensorAreaRect ABI mismatch imp=%lx enc=%s",
       sm ? (unsigned long)((uintptr_t)method_getImplementation(sm)-slide) : 0UL, senc ? senc : "null");
  }
  Method em=class_getInstanceMethod(dyn,sel_registerName("edgeInsets"));
  const char *eenc=em ? method_getTypeEncoding(em) : NULL;
  if(em && (uintptr_t)method_getImplementation(em)==0x1899f0078ULL+slide && eenc && !strcmp(eenc,"{NSDirectionalEdgeInsets=dddd}16@0:8")){
   dynamic_split_edge_insets_original=(MeizuDirInsets(*)(id,SEL))method_setImplementation(em,(IMP)dynamic_split_edge_insets);
   say("MEIZU UI: hooked DynamicSplit edgeInsets");
  } else {
   say("MEIZU UI: DynamicSplit edgeInsets ABI mismatch imp=%lx enc=%s",
       em ? (unsigned long)((uintptr_t)method_getImplementation(em)-slide) : 0UL, eenc ? eenc : "null");
  }
 }
 Class chain[8];unsigned depth=0;
 for(Class c=status_split;c && depth<8;c=class_getSuperclass(c)){
  BOOL common=NO;
  for(Class f=fallback;f;f=class_getSuperclass(f))if(c==f)common=YES;
  if(common)break;
  chain[depth++]=c;
 }
 while(depth){
  unsigned count=0;Method *methods=class_copyMethodList(object_getClass(chain[--depth]),&count);
  for(unsigned i=0;i<count;i++){
   SEL sel=method_getName(methods[i]);const char *name=sel_getName(sel);
   if(strcmp(name,"load") && strcmp(name,"initialize") && strcmp(name,"alloc") && strcmp(name,"allocWithZone:"))
    class_replaceMethod(object_getClass(fallback),sel,method_getImplementation(methods[i]),method_getTypeEncoding(methods[i]));
  }
  free(methods);
 }
 class_replaceMethod(object_getClass(fallback),sel_registerName("alloc"),(IMP)status_alloc,"@16@0:8");
 class_replaceMethod(object_getClass(fallback),sel_registerName("allocWithZone:"),(IMP)status_alloc_zone,"@24@0:8^v16");
 const char *spname=class_getName(status_split);
 say("MEIZU UI: %s status provider installed (di-y=%.1f)",spname?spname:"?",meizu_di_y_offset());
}
/* Camera-only Core Image prewarming dereferences an unavailable GPU entry
 * on this development root. Keep mediaserverd alive for real software HEIC
 * decoding used by Apple wallpaper layers. Pinned iOS16.5/20F66 method ABI. */
static void media_no_portrait_prewarm(__unused id self,__unused SEL cmd,__unused int version,__unused BOOL styles){}
static void media_image_added(__unused const struct mach_header *header,__unused intptr_t image_slide){
 static unsigned installed;
 if(installed)return;
 Class cls=objc_getClass("BWCoreImageFilterRenderer");
 if(!cls)return;
 Method method=class_getClassMethod(cls,sel_registerName("prewarmPortraitFilterVersion:semanticStyleFilters:"));
 if(!method || (uintptr_t)method_getImplementation(method)!=0x1a2115c0cULL+slide)return;
 method_setImplementation(method,(IMP)media_no_portrait_prewarm);installed=1;event(40);
 fprintf(stderr,"MEIZU MEDIA: portrait GPU prewarm skipped; Apple HEIC software decoder retained\n");
}
/* wpa_supplicant: its stdout/stderr (debug log) go to a pipe and from there line by line into the kernel log (kern.meizu_ui_log), as no job output reaches the serial. */
static void klog(const char *text){sysctlbyname("kern.meizu_ui_log",NULL,NULL,text,strlen(text)+1);}
static void *wpa_log_thread(void *arg){
 int fd=(int)(intptr_t)arg;char buf[240];size_t n=0;unsigned lines=0;char c;
 while(read(fd,&c,1)==1){
  if(c=='\n'||n>=230){
   buf[n]=0;
   if(n&&lines<5000&&!strstr(buf,"assphrase")&&!strstr(buf,"psk")&&!strstr(buf,"PSK")){char out[250];snprintf(out,sizeof out,"WPA: %s",buf);klog(out);lines++;}
   n=0;if(c!='\n'&&c>=32)buf[n++]=c;
  }else if(c>=32)buf[n++]=c;
 }
 return NULL;
}
static void wpa_log_redirect(void){
 int p[2];if(pipe(p))return;
 dup2(p[1],1);dup2(p[1],2);close(p[1]);
 pthread_t t;if(!pthread_create(&t,NULL,wpa_log_thread,(void*)(intptr_t)p[0])){pthread_detach(t);klog("MEIZU WPA: wpa_supplicant started, its log follows");}
}
/* D384: what PosterBoard throws, with its call stack (shared-cache addresses without the slide). */
static id (*poster_previous)(id);
static id poster_throw(id ex){
 static int shown;
 if(__sync_fetch_and_add(&shown,1)<10 && ex){
  SEL n=sel_registerName("name"),r=sel_registerName("reason");
  if(class_respondsToSelector(object_getClass(ex),r)){say_cf("MEIZU POSTER THROW name: ",(CFTypeRef)((id(*)(id,SEL))objc_msgSend)(ex,n));say_cf("MEIZU POSTER THROW reason: ",(CFTypeRef)((id(*)(id,SEL))objc_msgSend)(ex,r));}
  void *pc[24];int k=backtrace(pc,24);char b[230];size_t at=0;b[0]=0;
  for(int i=0;i<k;i++){at+=(size_t)snprintf(b+at,sizeof b-at," %lx",(unsigned long)((uintptr_t)pc[i]-slide));if(at>200){say("MEIZU POSTER BT:%s",b);at=0;b[0]=0;}}
  if(at)say("MEIZU POSTER BT:%s",b);
 }
 return poster_previous?poster_previous(ex):ex;
}
/* D390: -_imageForView: renders a preview view into a surface of the view's own size; a view of size zero gives no surface and an empty preview. */
struct meizu_rect {double x,y,w,h;};
static id (*poster_image_original)(id,SEL,id);
static struct meizu_rect rect_of(id o,const char *sel){return ((struct meizu_rect(*)(id,SEL))objc_msgSend)(o,sel_registerName(sel));}
static id poster_image(id self,SEL cmd,id view){
 static int shown;
 if(view){
  id layer=((id(*)(id,SEL))objc_msgSend)(view,sel_registerName("layer"));
  Class sc=objc_getClass("UIScreen");id screen=sc?((id(*)(id,SEL))objc_msgSend)((id)sc,sel_registerName("mainScreen")):NULL;
  double screen_scale=screen?((double(*)(id,SEL))objc_msgSend)(screen,sel_registerName("scale")):0.0;
  struct meizu_rect lb=layer?rect_of(layer,"bounds"):(struct meizu_rect){0,0,0,0},vb=rect_of(view,"bounds");
  double cs=layer?((double(*)(id,SEL))objc_msgSend)(layer,sel_registerName("contentsScale")):0.0;
  if(__sync_fetch_and_add(&shown,1)<16)say("MEIZU POSTER VIEW %s view %.0fx%.0f layer %.0fx%.0f contentsScale %.2f screenScale %.2f",object_getClassName(view),vb.w,vb.h,lb.w,lb.h,cs,screen_scale);
  /* D391: the output surface is layer size times contentsScale; a layer that was never given a scale gives a 0x0 surface. */
 }
 id img=poster_image_original(self,cmd,view);
 {static int shown2;if(__sync_fetch_and_add(&shown2,1)<16){struct meizu_size {double w,h;} sz;sz.w=-1;sz.h=-1;void *cg=NULL;
   if(img){sz=((struct meizu_size(*)(id,SEL))objc_msgSend)(img,sel_registerName("size"));cg=((void*(*)(id,SEL))objc_msgSend)(img,sel_registerName("CGImage"));}
   say("MEIZU POSTER IMAGE %s size %.0fx%.0f cgimage %s",img?"ok":"nil",sz.w,sz.h,cg?"yes":"no");}}
 return img;
}
/* D392: every preview render asks for a 0x0 surface; log what +bs_IOSurfaceWithWidth:height:options: is given and who asks. */
static id (*poster_surface_original)(id,SEL,long,long,void *);
static id poster_surface(id self,SEL cmd,long w,long h,void *opts){
 static int shown;
 if(w<=0 || h<=0){
  if(__sync_fetch_and_add(&shown,1)<8){
   void *pc[12];int k=backtrace(pc,12);char b[230];size_t at=0;b[0]=0;
   for(int i=1;i<k;i++)at+=(size_t)snprintf(b+at,sizeof b-at," %lx",(unsigned long)((uintptr_t)pc[i]-slide));
   say("MEIZU POSTER SURFACE w=%ld h=%ld opts=%lx BT:%s",w,h,(unsigned long)(opts?*(unsigned long*)opts:0),b);
  }
 }
 return poster_surface_original(self,cmd,w,h,opts);
}
static void poster_surface_install(void){
 SEL sel=sel_registerName("bs_IOSurfaceWithWidth:height:options:");
 for(int pass=0;pass<2;pass++){
  Class c=objc_getClass("IOSurface");if(!c)c=objc_getClass("BSIOSurface");
  Method m=c?(pass?class_getInstanceMethod(c,sel):class_getClassMethod(c,sel)):NULL;
  if(m){poster_surface_original=(id(*)(id,SEL,long,long,void *))method_setImplementation(m,(IMP)poster_surface);say("MEIZU POSTER: surface hook installed (%s)",pass?"instance":"class");return;}
 }
 say("MEIZU POSTER: no surface hook");
}
static void poster_image_install(void){
 unsigned n=0,hits=0;const char **names=objc_copyClassNamesForImage("/System/Library/PrivateFrameworks/PosterBoard.framework/PosterBoard",&n);SEL sel=sel_registerName("_imageForView:");
 for(unsigned i=0;names && i<n && !hits;i++){
  Class c=objc_getClass(names[i]);unsigned k=0;Method *m=c?class_copyMethodList(c,&k):NULL;
  for(unsigned j=0;j<k;j++)if(method_getName(m[j])==sel){poster_image_original=(id(*)(id,SEL,id))method_setImplementation(m[j],(IMP)poster_image);say("MEIZU POSTER: image hook on %s",names[i]);hits++;break;}
  free(m);
 }
 free(names);if(!hits)say("MEIZU POSTER: no image hook (%u classes)",n);
}
static void poster_diag(void){
 poster_image_install();
 poster_surface_install();
 id (*(*set)(id (*)(id)))(id)=(id (*(*)(id (*)(id)))(id))dlsym(RTLD_DEFAULT,"objc_setExceptionPreprocessor");
 if(set){poster_previous=set(poster_throw);say("MEIZU POSTER: exception log installed");}
}
/* D435: the Weather app shows no data and our Metal plug-in never ran in it (D433, D434), so this library goes into the process.
 * What its requests come back with: host, HTTP status and error codes only, never a path, a query, a header or a body. */
#include <sys/ucontext.h>
#include <signal.h>
static id d435_task[120];static unsigned d435_age[120];static pthread_mutex_t d435_lock=PTHREAD_MUTEX_INITIALIZER;
static void (*d435_resume0[2])(id,SEL);
static void d437_request(id task);
/* D437: finished tasks give their slot back (D435 stopped recording after 120 requests); every request is also printed as it starts */
static void d435_note(id task){
 int fresh=0;
 pthread_mutex_lock(&d435_lock);
 int at=-1,empty=-1;
 for(int i=0;i<120;i++){if(d435_task[i]==task){at=i;break;}if(!d435_task[i]&&empty<0)empty=i;}
 if(at<0){fresh=1;if(empty>=0){d435_age[empty]=0;d435_task[empty]=((id(*)(id,SEL))objc_msgSend)(task,sel_registerName("retain"));}}
 pthread_mutex_unlock(&d435_lock);
 if(fresh)d437_request(task);
}
static void d435_r0(id self,SEL cmd){d435_note(self);d435_resume0[0](self,cmd);}
static void d435_r1(id self,SEL cmd){d435_note(self);d435_resume0[1](self,cmd);}
static id d435_get(id o,const char *sel){SEL s=sel_registerName(sel);return o&&class_respondsToSelector(object_getClass(o),s)?((id(*)(id,SEL))objc_msgSend)(o,s):NULL;}
static long d435_long(id o,const char *sel){SEL s=sel_registerName(sel);return o&&class_respondsToSelector(object_getClass(o),s)?((long(*)(id,SEL))objc_msgSend)(o,s):0;}
static const char *d435_text(id o){return o?((const char*(*)(id,SEL))objc_msgSend)(o,sel_registerName("UTF8String")):"-";}
/* D437: host and path only; a query may carry a token or a position and is never printed */
static unsigned d437_requests;
static void d437_request(id task){
 id request=d435_get(task,"currentRequest");if(!request)request=d435_get(task,"originalRequest");
 id url=d435_get(request,"URL");
 say("MEIZU D437 %s request %u %.60s %.100s",getprogname(),__sync_add_and_fetch(&d437_requests,1),d435_text(d435_get(url,"host")),d435_text(d435_get(url,"path")));
}
static void d435_report(id task,const char *state){
 id request=d435_get(task,"currentRequest");if(!request)request=d435_get(task,"originalRequest");
 id url=d435_get(request,"URL"),response=d435_get(task,"response"),error=d435_get(task,"error");
 id info=d435_get(error,"userInfo"),under=info?((id(*)(id,SEL,id))objc_msgSend)(info,sel_registerName("objectForKey:"),(id)CFSTR("NSUnderlyingError")):NULL;
 say("MEIZU D435 %s %s host %.70s status %ld error %.28s %ld under %.28s %ld in %ld",getprogname(),state,d435_text(d435_get(url,"host")),
  d435_long(response,"statusCode"),d435_text(d435_get(error,"domain")),d435_long(error,"code"),d435_text(d435_get(under,"domain")),d435_long(under,"code"),
  d435_long(task,"countOfBytesReceived"));
}
static int d435_hooked;
static void d435_hook(void){
 if(d435_hooked)return;   /* D436: hooked on NSURLSessionTask */
 const char *names[2]={"__NSCFURLSessionTask","__NSCFLocalSessionTask"};IMP mine[2]={(IMP)d435_r0,(IMP)d435_r1};
 for(int i=0;i<2;i++){
  if(d435_resume0[i])continue;
  Class c=objc_getClass(names[i]);unsigned n=0;Method *list=c?class_copyMethodList(c,&n):NULL;
  for(unsigned k=0;k<n;k++)if(method_getName(list[k])==sel_registerName("resume")){d435_resume0[i]=(void(*)(id,SEL))method_setImplementation(list[k],mine[i]);d435_hooked++;say("MEIZU D435 weather watching %s",names[i]);}
  free(list);
 }
}
static void *d435_thread(void *unused){(void)unused;
 for(unsigned turn=0;;turn++){
  usleep(500000);
  if(!d435_hooked && turn<60)d435_hook();
  for(unsigned i=0;i<120;i++){
   pthread_mutex_lock(&d435_lock);id task=d435_task[i];pthread_mutex_unlock(&d435_lock);if(!task)continue;
   const long state=d435_long(task,"state");d435_age[i]++;
   if(state==3||d435_age[i]==40)d435_report(task,state==3?"done":"waiting");
   if(state==3){pthread_mutex_lock(&d435_lock);d435_task[i]=NULL;pthread_mutex_unlock(&d435_lock);((void(*)(id,SEL))objc_msgSend)(task,sel_registerName("release"));}
  }
 }
 return NULL;
}
static void d435_weather(void){
 say("MEIZU D435 weather probe loaded");
 d435_hook();
 pthread_t t;if(!pthread_create(&t,NULL,d435_thread,NULL))pthread_detach(t);
}
/* D435: SpringBoard sometimes recurses to death while raising an exception (D429, D431, D434); the kernel's ten frames show only the
 * loop. On a fault, walk the whole stack and print its oldest frames: what started it. Then the ordinary crash. */
static char d435_altstack[262144];
static void d435_fault(int sig,siginfo_t *info,void *context){(void)info;
 signal(sig,SIG_DFL);
 const ucontext_t *u=(const ucontext_t *)context;const uint64_t mask=0x0000007fffffffffULL;
 uint64_t fp=(uint64_t)arm_thread_state64_get_fp(u->uc_mcontext->__ss)&mask,ring[48];unsigned depth=0;
 while(fp && depth<400000){
  uint64_t pair[2]={0,0};vm_size_t got=0;
  if(vm_read_overwrite(mach_task_self(),(vm_address_t)fp,sizeof pair,(vm_address_t)pair,&got)!=KERN_SUCCESS || got!=sizeof pair || !pair[1])break;
  ring[depth%48]=pair[1]&mask;depth++;
  const uint64_t next=pair[0]&mask;if(next<=fp)break;fp=next;
 }
 say("MEIZU D435 stack depth %u signal %d, oldest frames last",depth,sig);
 const unsigned shown=depth<48?depth:48;
 for(unsigned i=0;i<shown;i++){
  const unsigned at=depth-shown+i;const uint64_t pc=ring[at%48];Dl_info d={0};dladdr((const void *)pc,&d);
  const char *image=d.dli_fname?strrchr(d.dli_fname,'/'):NULL;
  say("MEIZU D435 frame %u %.40s+0x%llx %.90s",at,image?image+1:"?",(unsigned long long)(d.dli_fbase?pc-(uint64_t)d.dli_fbase:pc),d.dli_sname?d.dli_sname:"?");
  usleep(3000);
 }
}
static void d435_stack_watch(void){
 stack_t alt={0};alt.ss_sp=d435_altstack;alt.ss_size=sizeof d435_altstack;
 struct sigaction mine;memset(&mine,0,sizeof mine);mine.sa_sigaction=d435_fault;mine.sa_flags=SA_SIGINFO|SA_ONSTACK;sigemptyset(&mine.sa_mask);
 const int a=sigaltstack(&alt,NULL),b=sigaction(SIGSEGV,&mine,NULL),b2=sigaction(SIGBUS,&mine,NULL);
 say("MEIZU D435 stack watch %d %d %d",a,b,b2);
}
/* D436: SpringBoard crashes in the abstract -[NSString initWithFormat:locale:arguments:] (Foundation 0x18163bd4c): an NSString instance
 * that is not the placeholder was asked to format (D429, D431, D434, D435). Its first caller is printed from C only (no Objective-C
 * call while NSString itself may be broken), once, then the original runs as before. */
static IMP d436_abstract0;static volatile int d436_busy;
/* D447: which thread, and what an NSString allocation gives right now (+allocWithZone: and the runtime's objc_alloc). */
static void d447_state(void){
 Class s=objc_getClass("NSString");if(!s)return;
 const uintptr_t *meta=(const uintptr_t *)(const void *)object_getClass((id)s);
 SEL awz=sel_registerName("allocWithZone:");
 const uintptr_t imp=(uintptr_t)class_getMethodImplementation(object_getClass((id)s),awz);
 say("MEIZU D447 state: main-thread %d allocWithZone imp %lx (unslid) metaclass words %lx %lx %lx",pthread_main_np(),
  (unsigned long)(imp-slide),(unsigned long)meta[1],(unsigned long)meta[2],(unsigned long)meta[3]);
 id a=((id(*)(Class,SEL,void*))objc_msgSend)(s,awz,NULL);
 id (*alloc)(Class)=(id(*)(Class))dlsym(RTLD_DEFAULT,"objc_alloc");id b=alloc?alloc(s):NULL;
 say("MEIZU D447 state: allocWithZone gives %s, objc_alloc gives %s",a?object_getClassName(a):"nil",b?object_getClassName(b):"nil");
}
static id d436_abstract(id self,SEL cmd,id format,id locale,void *arguments){
 if(!__sync_lock_test_and_set(&d436_busy,1)){
  void *frames[96];const int n=backtrace(frames,96);
  Class placeholder=objc_getClass("NSPlaceholderString");
  say("MEIZU D436 abstract NSString format: object %p class %s (placeholder class %s), %d frames",(void *)self,object_getClassName(self),placeholder?class_getName(placeholder):"?",n);
  d447_state();
  for(int i=1;i<n && i<48;i++){Dl_info d={0};dladdr(frames[i],&d);const char *image=d.dli_fname?strrchr(d.dli_fname,'/'):NULL;
   say("MEIZU D436 from %d %.40s+0x%lx %.90s",i,image?image+1:"?",(unsigned long)(d.dli_fbase?(uintptr_t)frames[i]-(uintptr_t)d.dli_fbase:(uintptr_t)frames[i]),d.dli_sname?d.dli_sname:"?");usleep(2000);}
 }
 return ((id(*)(id,SEL,id,id,void*))d436_abstract0)(self,cmd,format,locale,arguments);
}
static void d436_string_watch(void){
 Class s=objc_getClass("NSString");Method m=s?class_getInstanceMethod(s,sel_registerName("initWithFormat:locale:arguments:")):NULL;
 const uintptr_t want=0x18163bd4cULL+slide;
 if(m && (uintptr_t)method_getImplementation(m)==want){d436_abstract0=method_setImplementation(m,(IMP)d436_abstract);say("MEIZU D436 string watch set");}
 else say("MEIZU D436 string watch not set (implementation differs)");
}
/* D436: in Weather and in WeatherKit's token service: the XPC services it asks for, and its requests (NSURLSessionTask, the class
 * that implements resume on iOS 16.5; D435 hooked two that do not) */
static id (*d436_xpc_service0)(id,SEL,id);
static id d436_xpc_service(id self,SEL cmd,id name){say("MEIZU D436 %s asks for XPC service %.80s",getprogname(),d435_text(name));return d436_xpc_service0(self,cmd,name);}
static id (*d436_xpc_mach0)(id,SEL,id,unsigned long);
static id d436_xpc_mach(id self,SEL cmd,id name,unsigned long options){say("MEIZU D436 %s asks for mach service %.80s",getprogname(),d435_text(name));return d436_xpc_mach0(self,cmd,name,options);}
static void d436_weather_hooks(void){
 Class t=objc_getClass("NSURLSessionTask");Method m=t?class_getInstanceMethod(t,sel_registerName("resume")):NULL;
 if(m){d435_resume0[0]=(void(*)(id,SEL))method_setImplementation(m,(IMP)d435_r0);d435_hooked=1;}
 Class x=objc_getClass("NSXPCConnection");
 Method a=x?class_getInstanceMethod(x,sel_registerName("initWithServiceName:")):NULL;if(a)d436_xpc_service0=(id(*)(id,SEL,id))method_setImplementation(a,(IMP)d436_xpc_service);
 Method b=x?class_getInstanceMethod(x,sel_registerName("initWithMachServiceName:options:")):NULL;if(b)d436_xpc_mach0=(id(*)(id,SEL,id,unsigned long))method_setImplementation(b,(IMP)d436_xpc_mach);
 say("MEIZU D436 %s probe: task resume %s, xpc %d %d",getprogname(),m?"hooked":"missing",a!=NULL,b!=NULL);
 pthread_t th;if(!pthread_create(&th,NULL,d435_thread,NULL))pthread_detach(th);
}
/* D437: syncdefaultsd (com.apple.kvsd) aborts building a file URL from a nil path. A path that does not exist is handed on instead,
 * and the first callers are printed. */
static id (*d437_url0)(id,SEL,id,BOOL);
static unsigned d437_nils;
static id d437_url(id self,SEL cmd,id path,BOOL directory){
 if(!path){
  const unsigned n=__sync_add_and_fetch(&d437_nils,1);
  if(n<=3){
   void *frames[24];const int count=backtrace(frames,24);
   say("MEIZU D437 syncdefaultsd nil path %u directory %d",n,(int)directory);
   for(int i=1;i<count && i<14;i++){Dl_info d={0};dladdr(frames[i],&d);const char *image=d.dli_fname?strrchr(d.dli_fname,'/'):NULL;
    say("MEIZU D437 from %d %.40s+0x%lx %.90s",i,image?image+1:"?",(unsigned long)(d.dli_fbase?(uintptr_t)frames[i]-(uintptr_t)d.dli_fbase:(uintptr_t)frames[i]),d.dli_sname?d.dli_sname:"?");}
  }else if(!(n%100))say("MEIZU D437 syncdefaultsd nil paths so far %u",n);
  path=(id)CFSTR("/private/var/mobile/Library/SyncedPreferences/meizu-missing");
 }
 return d437_url0(self,cmd,path,directory);
}
static void d437_exception(id exception){
 id name=d435_get(exception,"name"),reason=d435_get(exception,"reason");
 say("MEIZU D437 %s uncaught %.60s: %.140s",getprogname(),d435_text(name),d435_text(reason));
}
static void d437_sync_hooks(void){
 const int made=mkdir("/private/var/mobile/Library/SyncedPreferences",0700);
 Class u=objc_getClass("NSURL");Method m=u?class_getInstanceMethod(u,sel_registerName("initFileURLWithPath:isDirectory:")):NULL;
 if(m)d437_url0=(id(*)(id,SEL,id,BOOL))method_setImplementation(m,(IMP)d437_url);
 void (*handler)(void (*)(id))=(void(*)(void(*)(id)))dlsym(RTLD_DEFAULT,"NSSetUncaughtExceptionHandler");
 if(handler)handler(d437_exception);
 say("MEIZU D437 syncdefaultsd guard: url %s, directory %s",m?"hooked":"missing",made==0?"made":"already or refused");
}
static void initialize(void){
 const char *name=getprogname();size_t size=0;
 const void *cache=_dyld_get_shared_cache_range(&size);
 event(1);
 if(!name || !cache)return;
 slide=(uintptr_t)cache-0x180000000ULL;
 fprintf(stderr,"MEIZU UI: compatibility loaded in %s; native kernel and HID\n",name);
 if(!strcmp(name,"Weather")||!strcmp(name,"com.apple.weatherkit.authservice")||!strcmp(name,"weatherd")){d436_weather_hooks();return;}   /* D436: nothing else of this library in them */
 if(!strcmp(name,"syncdefaultsd")){d437_sync_hooks();return;}   /* D437 */
 CFPreferencesSetAppValue(CFSTR("CAEnableDeepFramebuffer"),kCFBooleanFalse,kCFPreferencesCurrentApplication);
 CFPreferencesSetAppValue(CFSTR("CAEnableFramebufferCompression"),kCFBooleanFalse,kCFPreferencesCurrentApplication);
 CFPreferencesSetAppValue(CFSTR("CAEnableIOSurfaceCompression"),kCFBooleanFalse,kCFPreferencesCurrentApplication);
 CFPreferencesSetAppValue(CFSTR("ForceHasNoHomeButton"),kCFBooleanTrue,kCFPreferencesCurrentApplication);
 install_home_button_fix(name);
 install_artwork_subtype_override(name);
 if(!strcmp(name,"wpa_supplicant")){setvbuf(stdout,NULL,_IOLBF,0);setvbuf(stderr,NULL,_IOLBF,0);klog("MEIZU WPA: compat loaded in wpa_supplicant (line-buffered output)");return;}
 if(!strcmp(name,"mediaserverd")){
  _dyld_register_func_for_add_image(media_image_added);
 }else if(!strcmp(name,"backboardd")){
  install_display_context_exclusion_hook(name);
  event(2);
  Class pc=objc_getClass("BSPathProviderFactory");Method pm=pc?class_getClassMethod(pc,sel_registerName("pathProviderForSystemContainerForCurrentProcess")):NULL;
  if(pm)provider_original=(id(*)(id,SEL))method_setImplementation(pm,(IMP)provider);

  uintptr_t offset=0x1d5b45c58ULL+0x10+0x1a0-0x180000000ULL;
  if(offset>size || sizeof(uintptr_t)>size-offset){event(21);return;}
  uintptr_t *slot=(uintptr_t*)((uintptr_t)cache+offset);
  if(*slot!=0x1882e2548ULL+slide){fprintf(stderr,"MEIZU UI: renderer ABI differs; no patch applied\n");return;}
  vm_address_t page=(vm_address_t)slot&~(vm_address_t)(vm_page_size-1);
  if(vm_protect(mach_task_self(),page,vm_page_size,FALSE,VM_PROT_READ|VM_PROT_WRITE|VM_PROT_COPY)!=KERN_SUCCESS)return;
  event(3);renderer_original=(void*(*)(void*))*slot;*slot=(uintptr_t)renderer;
  vm_protect(mach_task_self(),page,vm_page_size,FALSE,VM_PROT_READ);
  fprintf(stderr,"MEIZU UI: renderer fallback installed\n");
 }else if(!strcmp(name,"SpringBoard")){
  d436_string_watch();   /* D436: only the source of the NSString abstract-method crash */
  event(10);
  restore_auto_lock_policy();
  observe_idle_policy();
  install_telephony_guard();
  idle_ticker();
  tap_wake_ticker();
  (void)net_diag_start;(void)gestalt_probe;   /* D239: network and MobileGestalt diagnostics off */
  dispatch_async_f(dispatch_get_main_queue(),NULL,d447_late);   /* D447: open_start and d425_start, after the initializers */
  /* D436: the D428 launch image hooks, the D429 trigger and the D432 touch hook are no longer installed (SpringBoard crash suspects) */
  (void)d428_start;(void)d429_start;(void)d432_send;
  apply_dynamic_island_gestalt();
  install_display_context_exclusion_hook(name);
  install_aperture_metrics_hook();
  status_provider();
  install_home_layout();
  Method a=checked_method("SBLockdownManager","_setupActivationState",0x1c4bc8dfcULL);
  Method b=checked_method("SBSetupManager","_setSetupRequiredReason:",0x1c4cdd3a4ULL);
  if(a && b){
   event(11);
   method_setImplementation(a,(IMP)activation);
   setup_original=(void(*)(id,SEL,long))method_setImplementation(b,(IMP)setup);
   CFPreferencesSetAppValue(CFSTR("BSUIVibrancyEffectViewDisabled"),kCFBooleanFalse,kCFPreferencesCurrentApplication);
   fprintf(stderr,"MEIZU UI: development-root setup and software appearance compatibility installed\n");
  }else fprintf(stderr,"MEIZU UI: SpringBoard ABI differs; no patch applied\n");
 }else if(!strcmp(name,"chronod") || !strcmp(name,"liveactivitiesd") || !strcmp(name,"PosterBoard")){
  if(!strcmp(name,"PosterBoard"))poster_diag();
  Class pc=objc_getClass("BSPathProviderFactory");Method pm=pc?class_getClassMethod(pc,sel_registerName("pathProviderForSystemContainerForCurrentProcess")):NULL;
  if(pm)provider_original=(id(*)(id,SEL))method_setImplementation(pm,(IMP)provider);
 }else if(!strncmp(name,"containermanagerd",17)){
  event(15);
  Class cls=objc_getClass("MCMUserIdentityCache");
  Method method=cls?class_getClassMethod(cls,sel_registerName("personasAreSupported")):NULL;
  if(method && (uintptr_t)method_getImplementation(method)==0x1c3ea6298ULL+slide){
   event(16);method_setImplementation(method,(IMP)personas);
   fprintf(stderr,"MEIZU UI: container identity uses the single-user root\n");
  }
 }
}

/* Objective-C +load precedes image C initializers that query container identity. */
__attribute__((objc_root_class))
@interface MeizuDesktopBootstrap
+ (void)load;
@end
@implementation MeizuDesktopBootstrap
+ (void)load { initialize(); }
@end

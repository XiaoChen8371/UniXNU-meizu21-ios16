/*
 * Built-in AMFI interface for SWEET.
 *
 * On Apple platforms AppleMobileFileIntegrity registers this interface and
 * provides entitlements through the closed CoreEntitlements library. SWEET
 * has neither, and code signing reaches it on every exec (ubc_cs_blob_add).
 *
 * Entitlements: when a code signature is added, its XML entitlements blob
 * (already checked against the code directory) is parsed into a
 * SweetEntitlements object (iokit/Kernel/arm/SweetEntitlements.cpp), set as
 * the blob's csb_entitlements, and every query is answered from it. DER-only
 * signatures get none. Code signature and page hash validation stay with the
 * kernel. Trust caches remain unavailable (no Image4), so the TrustCache
 * interface is left at version 0.
 *
 * Platform binaries: AMFI marks binaries whose cdhash is in a trust cache
 * as platform binaries from its vnode_check_signature MAC hook. Without
 * trust caches, the SWEET policy below marks every binary on the root
 * filesystem instead (the iOS system binaries are ad-hoc signed and are
 * platform binaries only through the static trust cache).
 *
 * Interfaces no kernel path uses on SWEET (they serve other Apple kexts)
 * panic with a clear message instead of being NULL.
 */
#if defined(ARM64_BOARD_CONFIG_SWEET)
#include <kern/debug.h>
#include <pexpert/pexpert.h>
#include <kern/startup.h>
#include <libkern/amfi/amfi.h>
#include <mach/kern_return.h>
#include <sys/codesign.h>
#include <sys/mount.h>
#include <sys/param.h>
#include <sys/priv.h>
#include <sys/proc.h>
#include <sys/systm.h>
#include <sys/ubc_internal.h>
#include <sys/vnode.h>
#include <security/mac_policy.h>
#include "Meizu21SystemAppPaths.h"

/* iokit/Kernel/arm/SweetEntitlements.cpp */
void *sweet_entitlements_create(const CS_GenericBlob *blob, size_t blob_len);
void *sweet_entitlements_copy_dict(const void *ent);
bool sweet_entitlements_copy_xml(const void *ent, CS_GenericBlob **out);
bool sweet_entitlements_bool(const void *ent, const char *name);
bool sweet_entitlements_string(const void *ent, const char *name, const char *value);
void *sweet_entitlements_copy_object(const void *ent, const char *name);
unsigned int sweet_entitlements_count(const void *ent);
extern void osobject_release(void *object);

/* boot-arg sweet_amfi_debug=1: log the entitlements attached to each signature. */
static TUNABLE(uint32_t, sweet_amfi_debug, "sweet_amfi_debug", 0);

/* The entitlements object of a process's main binary, or NULL. */
static void *
sweet_proc_entitlements(proc_t proc)
{
	struct cs_blob *blob = csproc_get_blob(proc);
	return blob != NULL ? csblob_os_entitlements_get(blob) : NULL;
}

static void
sweet_amfi_entitlements_invalidate(__unused void *os_entitlements)
{
	/* Queries already require a valid signature (csblob_get_entitlements). */
}

static void *
sweet_amfi_entitlements_as_dict(void *os_entitlements)
{
	return sweet_entitlements_copy_dict(os_entitlements);
}

static CEError_t
sweet_amfi_entitlements_query(__unused void *os_entitlements,
    __unused uint8_t cdhash[CS_CDHASH_LEN], __unused CEQuery_t query,
    __unused size_t query_length)
{
	panic("SWEET AMFI: CoreEntitlements queries are not implemented");
}

static bool
sweet_amfi_entitlements_get_transmuted(__unused void *os_entitlements,
    __unused const CS_GenericBlob **blob)
{
	return false;
}

static bool
sweet_amfi_entitlements_get_xml(void *os_entitlements, CS_GenericBlob **blob)
{
	return sweet_entitlements_copy_xml(os_entitlements, blob);
}

static bool
sweet_amfi_get_legacy_profile_exemptions(__unused const uint8_t **profile,
    __unused size_t *profile_length)
{
	return false;
}

static bool
sweet_amfi_get_udid(__unused const uint8_t **udid, __unused size_t *udid_length)
{
	return false;
}

static void *
sweet_amfi_query_context_to_object(__unused CEQueryContext_t ctx)
{
	panic("SWEET AMFI: CoreEntitlements query contexts are not implemented");
}

static kern_return_t
sweet_amfi_adjust_with_monitor(__unused void *os_entitlements,
    __unused const CEQueryContext_t ce_ctx, __unused const void *monitor_sig_obj,
    __unused const char *identity, __unused const uint32_t code_signing_flags)
{
	/* SWEET has no code signing monitor. */
	return KERN_NOT_SUPPORTED;
}

/*
 * Attach the parsed XML entitlements to a code signature being added. This
 * must happen in the vnode_check_signature MAC hook, like AMFI does: later,
 * converting a 4K-page signature to multilevel hashes drops the XML blob.
 * Nothing is granted when the blob is missing, unreadable or does not match
 * its code directory hash.
 */
static void
sweet_amfi_attach_entitlements(struct cs_blob *code_signing_blob)
{
	void *xml = NULL;
	size_t xml_len = 0;

	if (csblob_get_entitlements(code_signing_blob, &xml, &xml_len) != 0) {
		printf("SWEET AMFI: %s: entitlements do not match the code directory, granting none\n",
		    csblob_get_identity(code_signing_blob));
		return;
	}
	if (xml == NULL) {
		return;                 /* no XML entitlements */
	}
	void *ent = sweet_entitlements_create(xml, xml_len);
	if (ent == NULL) {
		printf("SWEET AMFI: %s: unreadable entitlements (%zu bytes), granting none\n",
		    csblob_get_identity(code_signing_blob), xml_len);
		return;
	}
	if (sweet_amfi_debug) {
		/* The test keys only exist in tools/mkinit.py test signatures. */
		printf("SWEET AMFI: %s: %u entitlements (test: bool %d string %d array %d)\n",
		    csblob_get_identity(code_signing_blob), sweet_entitlements_count(ent),
		    sweet_entitlements_bool(ent, "com.apple.private.sweet.test-bool"),
		    sweet_entitlements_string(ent, "com.apple.private.sweet.test-string", "hello"),
		    sweet_entitlements_string(ent, "com.apple.private.sweet.test-array", "two"));
	}
	csblob_os_entitlements_set(code_signing_blob, ent);    /* takes a reference */
	osobject_release(ent);
}

static kern_return_t
sweet_amfi_adjust_without_monitor(__unused void *os_entitlements,
    __unused struct cs_blob *code_signing_blob)
{
	/* Entitlements were attached in sweet_amfi_vnode_check_signature. */
	return KERN_SUCCESS;
}

static kern_return_t
sweet_amfi_query_boolean(const void *os_entitlements, const char *entitlement_name)
{
	return sweet_entitlements_bool(os_entitlements, entitlement_name) ? KERN_SUCCESS : KERN_DENIED;
}

static kern_return_t
sweet_amfi_query_boolean_with_proc(const proc_t proc, const char *entitlement_name)
{
	return sweet_amfi_query_boolean(sweet_proc_entitlements(proc), entitlement_name);
}

static kern_return_t
sweet_amfi_query_string(const void *os_entitlements,
    const char *entitlement_name, const char *entitlement_value)
{
	return sweet_entitlements_string(os_entitlements, entitlement_name, entitlement_value) ?
	       KERN_SUCCESS : KERN_DENIED;
}

static kern_return_t
sweet_amfi_query_string_with_proc(const proc_t proc,
    const char *entitlement_name, const char *entitlement_value)
{
	return sweet_amfi_query_string(sweet_proc_entitlements(proc), entitlement_name,
	           entitlement_value);
}

static kern_return_t
sweet_amfi_copy_object(const void *os_entitlements,
    const char *entitlement_name, void **entitlement_object)
{
	void *obj = sweet_entitlements_copy_object(os_entitlements, entitlement_name);
	if (entitlement_object) {
		*entitlement_object = obj;
	} else if (obj) {
		osobject_release(obj);
	}
	return obj ? KERN_SUCCESS : KERN_NOT_FOUND;
}

static kern_return_t
sweet_amfi_copy_object_with_proc(const proc_t proc,
    const char *entitlement_name, void **entitlement_object)
{
	return sweet_amfi_copy_object(sweet_proc_entitlements(proc), entitlement_name,
	           entitlement_object);
}

static const amfi_t sweet_amfi = {
	.OSEntitlements_invalidate = sweet_amfi_entitlements_invalidate,
	.OSEntitlements_asdict = sweet_amfi_entitlements_as_dict,
	.OSEntitlements_query = sweet_amfi_entitlements_query,
	.OSEntitlements_get_transmuted = sweet_amfi_entitlements_get_transmuted,
	.OSEntitlements_get_xml = sweet_amfi_entitlements_get_xml,
	/* CoreEntitlements is only used by the PMAP_CS code signing monitor. */
	.get_legacy_profile_exemptions = sweet_amfi_get_legacy_profile_exemptions,
	.get_udid = sweet_amfi_get_udid,
	.query_context_to_object = sweet_amfi_query_context_to_object,
	/* .TrustCache stays version 0: trust caches are unavailable without Image4. */
	.OSEntitlements = {
		.version = OSENTITLEMENTS_INTERFACE_VERSION,
		.adjustContextWithMonitor = sweet_amfi_adjust_with_monitor,
		.adjustContextWithoutMonitor = sweet_amfi_adjust_without_monitor,
		.queryEntitlementBoolean = sweet_amfi_query_boolean,
		.queryEntitlementBooleanWithProc = sweet_amfi_query_boolean_with_proc,
		.queryEntitlementString = sweet_amfi_query_string,
		.queryEntitlementStringWithProc = sweet_amfi_query_string_with_proc,
		.copyEntitlementAsOSObject = sweet_amfi_copy_object,
		.copyEntitlementAsOSObjectWithProc = sweet_amfi_copy_object_with_proc,
	},
};

__startup_func
static void
sweet_amfi_register(void)
{
	amfi_interface_register(&sweet_amfi);
	printf("SWEET AMFI: built-in interface registered (XML entitlements)\n");
}
STARTUP(EARLY_BOOT, STARTUP_RANK_MIDDLE, sweet_amfi_register);

/*
 * The signature reached this hook validated, so mark it CS_SIGNED like AMFI
 * does: exec copies the flag to the process, and csproc_get_blob() (csops
 * status, cdhash, platform and entitlement queries by process) ignores
 * processes without it. Every signed binary on the root filesystem is a
 * platform binary. New signatures (ubc_cs_blob_add passes its writable copy;
 * revalidation passes the read-only blob itself) get their entitlements here.
 */
static int
sweet_amfi_vnode_check_signature(struct vnode *vp, __unused struct label *label,
    __unused cpu_type_t cpu_type, struct cs_blob *cs_blob,
    unsigned int *cs_flags, __unused unsigned int *signer_type,
    __unused int flags, __unused unsigned int platform,
    __unused char **fatal_failure_desc, __unused size_t *fatal_failure_desc_len)
{
	mount_t mp = vnode_mount(vp);
	*cs_flags |= CS_SIGNED;
	if (mp != NULL && (vfs_flags(mp) & MNT_ROOTFS)) {
		*cs_flags |= CS_PLATFORM_BINARY;
	}
	if (cs_blob != cs_blob->csb_ro_addr && cs_blob->csb_entitlements == NULL) {
		sweet_amfi_attach_entitlements(cs_blob);
	}
	return 0;
}

/* XNU's own executable-path helper holds/revalidates the text vnode. */
extern int proc_pidpathinfo_internal(proc_t, uint64_t, char *, uint32_t, int32_t *);
#include "Meizu21TccCompatibility.h"
#include "MeizuContainerPath.h"

/*
 * Policy "Sandbox": libsystem_sandbox calls __mac_syscall("Sandbox", op,
 * arg). Without a policy of that name every call fails with ENOPOLICY and
 * launchd reports mach lookups as "error = 159: Sandbox restriction"
 * (backboardd cannot reach mobilegestalt or iohideventsystem; tccd:
 * "profile not found"). SWEET runs without a sandbox: operations succeed
 * (checks allow, profile init is accepted); the few that must return
 * data (container paths, extension tokens) fail with ENOENT, except the
 * narrow native unconfined result for tccd's MediaLibrary/Photos requests.
 * The first use of each operation number is logged.
 */
#include <sys/sysctl.h>
static int meizu_ui_event SYSCTL_HANDLER_ARGS {
 int event=0,enabled=0;
 PE_parse_boot_argn("meizu_ui_compat",&enabled,sizeof(enabled));
 if(enabled!=1 || !req->newptr || req->newlen!=sizeof(event))return EINVAL;
 int error=SYSCTL_IN(req,&event,sizeof(event));if(error)return error;
 char name[32];proc_name(proc_selfpid(),name,sizeof(name));
 printf("MEIZU UI EVENT: %s[%d] stage=%d\n",name,proc_selfpid(),event);
 return 0;
}
static int meizu_ui_log SYSCTL_HANDLER_ARGS {
 int enabled=0;char buf[256];
 PE_parse_boot_argn("meizu_ui_compat",&enabled,sizeof(enabled));
 if(enabled!=1 || !req->newptr || req->newlen<1 || req->newlen>=sizeof(buf))return EINVAL;
 int error=SYSCTL_IN(req,buf,req->newlen);if(error)return error;
 buf[req->newlen]=0;
 for(unsigned i=0;buf[i];i++)if(buf[i]<' '||buf[i]>'~')buf[i]=' ';
 char name[32];proc_name(proc_selfpid(),name,sizeof(name));
 printf("MEIZU UI LOG: %s[%d] %s\n",name,proc_selfpid(),buf);
 return 0;
}
SYSCTL_PROC(_kern,OID_AUTO,meizu_ui_log,CTLTYPE_STRING|CTLFLAG_WR|CTLFLAG_ANYBODY|CTLFLAG_LOCKED,0,0,meizu_ui_log,"A","Native development UI text log");
volatile int meizu21_tap_wake;
static int meizu_tap_wake SYSCTL_HANDLER_ARGS {
 int v=0,enabled=0;
 PE_parse_boot_argn("meizu_ui_compat",&enabled,sizeof(enabled));
 if(enabled!=1 || !req->newptr || req->newlen!=sizeof(v))return EINVAL;
 int error=SYSCTL_IN(req,&v,sizeof(v));if(error)return error;
 meizu21_tap_wake=v?1:0;
 printf("MEIZU TAP WAKE: system setting=%d\n",meizu21_tap_wake);
 return 0;
}
SYSCTL_PROC(_kern,OID_AUTO,meizu_tap_wake,CTLTYPE_INT|CTLFLAG_WR|CTLFLAG_ANYBODY|CTLFLAG_LOCKED,0,0,meizu_tap_wake,"I","iOS Tap to Wake setting, set by SpringBoard compat");
/* D231: command word for SpringBoard (set from the serial "open" command, cleared by SpringBoard after it acts): 1 open Settings, 2 open Safari. */
int meizu_ui_cmd;
SYSCTL_INT(_kern,OID_AUTO,meizu_ui_cmd,CTLFLAG_RW|CTLFLAG_ANYBODY|CTLFLAG_LOCKED,&meizu_ui_cmd,0,"UI command for SpringBoard compat");
/* D243: Turnip render mode chosen at run time (serial "tune tu N", then "tune respring 1"): 0 boot argument, 1 sysmem, 2 gmem, 3 Turnip per pass */
int meizu_tu_mode = 4;   /* D300: autotune profiled_imm + tune_small (3 was the bandwidth estimate) */
int meizu_tu_mode_d293 = 3;   /* D293: Turnip chooses sysmem or gmem per pass (TU_DEBUG=nocb) unless tune tu says otherwise */
/* D244: 1 = Turnip skips CPU waits on syncs already in the ring (GPU orders them), 0 = old CPU wait. Serial "tune order N". */
static TUNABLE(int, meizu_gpu_ends_tunable, "meizu21_gpu_ends", 1);
SYSCTL_INT(_kern,OID_AUTO,meizu_gpu_ends,CTLFLAG_RD|CTLFLAG_ANYBODY|CTLFLAG_LOCKED,&meizu_gpu_ends_tunable,0,"D247 Turnip batches ordered by their ends");
static TUNABLE(int, meizu_gpu_rowdispatch_tunable, "meizu21_gpu_rowdispatch", 1);
SYSCTL_INT(_kern,OID_AUTO,meizu_gpu_rowdispatch,CTLFLAG_RD|CTLFLAG_ANYBODY|CTLFLAG_LOCKED,&meizu_gpu_rowdispatch_tunable,0,"D253 row copies by dispatch on Turnip");
/* D403: the surfaces on the panel (see SweetFramebuffer.cpp meizu_zc_screen_ids) and the switch of the render server's guard (1 waits). */
extern uint64_t meizu_zc_screen_ids(void);
static int meizu_zc_screen SYSCTL_HANDLER_ARGS {uint64_t v=meizu_zc_screen_ids();return SYSCTL_OUT(req,&v,sizeof(v));}
SYSCTL_PROC(_kern,OID_AUTO,meizu_zc_screen,CTLTYPE_QUAD|CTLFLAG_RD|CTLFLAG_ANYBODY|CTLFLAG_LOCKED,0,0,meizu_zc_screen,"Q","D403 surfaces the panel reads");
int meizu_zc_guard=1;
SYSCTL_INT(_kern,OID_AUTO,meizu_zc_guard,CTLFLAG_RW|CTLFLAG_ANYBODY|CTLFLAG_LOCKED,&meizu_zc_guard,0,"D403 render server waits for surfaces on the panel");
int meizu_sync_commit=0;
SYSCTL_INT(_kern,OID_AUTO,meizu_sync_commit,CTLFLAG_RD|CTLFLAG_ANYBODY|CTLFLAG_LOCKED,&meizu_sync_commit,0,"D262 render server commits return once submitted");
int meizu_gpu_prof=0;
SYSCTL_INT(_kern,OID_AUTO,meizu_gpu_prof,CTLFLAG_RD|CTLFLAG_ANYBODY|CTLFLAG_LOCKED,&meizu_gpu_prof,0,"D245 GPU per-command-buffer profile");
int meizu_gpu_order=1;
SYSCTL_INT(_kern,OID_AUTO,meizu_gpu_order,CTLFLAG_RD|CTLFLAG_ANYBODY|CTLFLAG_LOCKED,&meizu_gpu_order,0,"Turnip GPU-side ordering");
SYSCTL_INT(_kern,OID_AUTO,meizu_tu_mode,CTLFLAG_RD|CTLFLAG_ANYBODY|CTLFLAG_LOCKED,&meizu_tu_mode,0,"Turnip render mode override");
SYSCTL_PROC(_kern,OID_AUTO,meizu_ui_event,CTLTYPE_INT|CTLFLAG_WR|CTLFLAG_ANYBODY|CTLFLAG_LOCKED,0,0,meizu_ui_event,"I","Native development UI startup event");

/* Haptics from user space (the audio plug-in's "Actuator" device): 1 tap, 2 long vibration, 3 stop, 100 plug-in loaded. */
extern void meizu21_haptic_request(unsigned);
static int meizu_haptic SYSCTL_HANDLER_ARGS {
 int code=0;
 if(!req->newptr || req->newlen!=sizeof(code))return EINVAL;
 int error=SYSCTL_IN(req,&code,sizeof(code));if(error)return error;
 if(code<1 || code>100)return EINVAL;
 meizu21_haptic_request((unsigned)code);
 return 0;
}
SYSCTL_PROC(_kern,OID_AUTO,meizu_haptic,CTLTYPE_INT|CTLFLAG_WR|CTLFLAG_ANYBODY|CTLFLAG_LOCKED,0,0,meizu_haptic,"I","Vibration motor request");

/* Stage 12q/12t: Aicy Ring, hardware mBack, and root-only Wi-Fi auto-save/auto-join sysctls */
extern unsigned meizu21_ring_cmd(const char *cmd, char *out, unsigned cap);
extern unsigned meizu21_ring_status(char *out, unsigned cap);
extern unsigned meizu21_mback_cmd(const char *cmd, char *out, unsigned cap);
extern unsigned meizu21_mback_status(char *out, unsigned cap);
extern unsigned meizu21_wifi_cmd(const char *cmd, char *out, unsigned cap, int allowExport);
extern unsigned meizu21_wifi_status(char *out, unsigned cap);
static int meizu_ring_sysctl SYSCTL_HANDLER_ARGS {
 char out[320]; out[0]=0;
 if (req->newptr) {
  char cmd[128]; size_t n = req->newlen; if (n >= sizeof(cmd)) n = sizeof(cmd) - 1;
  int error = SYSCTL_IN(req, cmd, n); if (error) return error;
  cmd[n] = 0; while (n > 0 && (cmd[n-1] == '\n' || cmd[n-1] == '\r' || cmd[n-1] == 0)) cmd[--n] = 0;
  meizu21_ring_cmd(cmd, out, sizeof(out));
 } else {
  meizu21_ring_status(out, sizeof(out));
 }
 if (!req->oldptr && req->newptr) return 0;
 return SYSCTL_OUT(req, out, strlen(out) + 1);
}
SYSCTL_PROC(_kern,OID_AUTO,meizu_ring,CTLTYPE_STRING|CTLFLAG_RW|CTLFLAG_ANYBODY|CTLFLAG_LOCKED,0,0,meizu_ring_sysctl,"A","Meizu 21 Aicy Ring LED control");
static int meizu_mback_sysctl SYSCTL_HANDLER_ARGS {
 char out[384]; out[0]=0;
 if (req->newptr) {
  char cmd[128]; size_t n = req->newlen; if (n >= sizeof(cmd)) n = sizeof(cmd) - 1;
  int error = SYSCTL_IN(req, cmd, n); if (error) return error;
  cmd[n] = 0; while (n > 0 && (cmd[n-1] == '\n' || cmd[n-1] == '\r' || cmd[n-1] == 0)) cmd[--n] = 0;
  meizu21_mback_cmd(cmd, out, sizeof(out));
 } else {
  meizu21_mback_status(out, sizeof(out));
 }
 if (!req->oldptr && req->newptr) return 0;
 return SYSCTL_OUT(req, out, strlen(out) + 1);
}
SYSCTL_PROC(_kern,OID_AUTO,meizu_mback,CTLTYPE_STRING|CTLFLAG_RW|CTLFLAG_ANYBODY|CTLFLAG_LOCKED,0,0,meizu_mback_sysctl,"A","Meizu 21 hardware mBack control");
/* Root-only write (no CTLFLAG_ANYBODY): unprivileged apps cannot export or inject Wi-Fi credentials */
static int meizu_wifi_sysctl SYSCTL_HANDLER_ARGS {
 char out[1024]; out[0]=0;
 if (req->newptr) {
  char cmd[320]; size_t n = req->newlen; if (n >= sizeof(cmd)) n = sizeof(cmd) - 1;
  int error = SYSCTL_IN(req, cmd, n); if (error) return error;
  cmd[n] = 0; while (n > 0 && (cmd[n-1] == '\n' || cmd[n-1] == '\r' || cmd[n-1] == 0)) cmd[--n] = 0;
  meizu21_wifi_cmd(cmd, out, sizeof(out), 1);
  bzero(cmd, sizeof(cmd));
 } else {
  meizu21_wifi_status(out, sizeof(out));
 }
 if (!req->oldptr && req->newptr) { bzero(out, sizeof(out)); return 0; }
 int rc = SYSCTL_OUT(req, out, strlen(out) + 1);
 bzero(out, sizeof(out));
 return rc;
}
SYSCTL_PROC(_kern,OID_AUTO,meizu_wifi,CTLTYPE_STRING|CTLFLAG_RW|CTLFLAG_LOCKED,0,0,meizu_wifi_sysctl,"A","Meizu 21 Wi-Fi auto-save and auto-join bridge");

static uint64_t sweet_sandbox_seen;

static int
sweet_sandbox_syscall(struct proc *p, int call, user_addr_t arg)
{
	if (call >= 0 && call < 64 && !(sweet_sandbox_seen & (1ULL << call))) {
		sweet_sandbox_seen |= 1ULL << call;
		char name[32];
		proc_name(proc_pid(p), name, sizeof(name));
		printf("SWEET Sandbox: %s op %d\n", name, call);
	}
	int meizu_ui = 0;
	PE_parse_boot_argn("meizu_ui_compat", &meizu_ui, sizeof(meizu_ui));
	if (meizu_ui == 1 && call == 4) return meizu_container_path(arg);
	if (meizu_ui == 1 && call == 0x43) return 0;
	switch (call) {
	case 5:         /* exact tccd media-library requests after TCC authorization */
		return meizu21_tcc_extension_issue(p, arg);
	case 4:         /* container path (audit token / pid) */
	case 6:         /* extension consume */
	case 0x43:      /* container expected */
		return ENOENT;
	default:
		return 0;
	}
}

/* The owner's iOS 16 dyld calls AMFI op 0x5a with {u64 input, u64 *output}.
 * Its SyscallDelegate returns zero permissions on ENOPOLICY. In particular,
 * original app-private frameworks then fail before @rpath is expanded.
 * Supply only ALLOW_AT_PATH (Apple dyld-1042.1), for restored system bundles.
 * Do not enable DYLD environment overrides, interposing, trust-cache calls,
 * or failed library insertion. Signature/page validation remains unchanged.
 */
static int
meizu21_user_app_path(const char *path)
{
	static const char *const prefixes[] = {
		"/private/var/mobile/MeizuApps/",
		"/var/mobile/MeizuApps/",
		"/private/var/containers/Bundle/Application/",
		"/var/containers/Bundle/Application/",
	};
	if (!path || path[0] != '/') return 0;
	const char *component = path + 1;
	for (;;) {
		const char *end = component;
		while (*end && *end != '/') ++end;
		size_t n = (size_t)(end - component);
		if (!n || (n == 1 && component[0] == '.') ||
		    (n == 2 && component[0] == '.' && component[1] == '.')) return 0;
		if (!*end) break;
		component = end + 1;
	}
	size_t plen = strlen(path);
	if (plen == 0 || path[plen - 1] == '/') return 0;
	for (unsigned i = 0; i < sizeof(prefixes) / sizeof(prefixes[0]); ++i) {
		size_t n = strlen(prefixes[i]);
		if (!strncmp(path, prefixes[i], n) && path[n]) return 1;
	}
	return 0;
}

static int
sweet_amfi_syscall(struct proc *p, int call, user_addr_t arg)
{
	struct { uint64_t input; user_addr_t output; } request;
	uint64_t permissions = 1; /* AMFI_DYLD_OUTPUT_ALLOW_AT_PATH */
	char path[MAXPATHLEN] = {0};
	int32_t ignored = 0;
	int error;
	int meizu_ui = 0;
	if (call == 0x60) { /* boot-arg state: AMFI not enforcing (bits 0x86) */
		static int logged;
		uint64_t state = 0x86;
		if (!logged) { logged = 1; printf("SWEET AMFI: boot-arg state query from %s answered not-enforcing (0x86)\n", p->p_name); }
		return copyout(&state, arg, sizeof(state));
	}
	if (call != 0x5a) return ENOPOLICY;
	if ((error = copyin(arg, &request, sizeof(request))) != 0) return error;
	if (proc_issetugid(p))
		return ENOPOLICY;
	if (proc_pidpathinfo_internal(p, 0, path, sizeof(path), &ignored) != 0 ||
	    memchr(path, '\0', sizeof(path)) == NULL) return ENOPOLICY;
	if (meizu21_user_app_path(path)) {
		error = copyout(&permissions, request.output, sizeof(permissions));
		if (!error) {
			char name[32];
			proc_name(proc_pid(p), name, sizeof(name));
			printf("MEIZU21 DYLD PATH: %s permissions=%llu (user app, in=0x%llx)\n", name, permissions, request.input);
		}
		return error;
	}
	/* Simulator, restricted/encrypted and unknown input flags keep the old policy. */
	if (request.input != 0 || !csproc_get_platform_binary(p))
		return ENOPOLICY;
	/* Local development root: path variables only for the four UI jobs whose
	 * bootstrap plists specify our image-bound compatibility library. */
	PE_parse_boot_argn("meizu_ui_compat", &meizu_ui, sizeof(meizu_ui));
	meizu_ui = meizu_ui == 1 &&
	    (!strcmp(path,"/usr/libexec/backboardd") ||
	     !strcmp(path,"/usr/libexec/containermanagerd") ||
	     !strcmp(path,"/usr/libexec/containermanagerd_system") ||
	     !strcmp(path,"/usr/sbin/mediaserverd") ||
	     !strcmp(path,"/Applications/PosterBoard.app/PosterBoard") ||
	     !strcmp(path,"/System/Library/PrivateFrameworks/SessionCore.framework/Support/liveactivitiesd") ||
	     !strcmp(path,"/System/Library/PrivateFrameworks/ChronoCore.framework/Support/chronod") ||
	     (strlen(path)>20 && !strcmp(path+strlen(path)-20,"/Weather.app/Weather")) ||   /* D435 */
	     !strcmp(path,"/System/Library/Frameworks/WeatherKit.framework/XPCServices/com.apple.weatherkit.authservice.xpc/com.apple.weatherkit.authservice") ||   /* D436 */
	     !strcmp(path,"/System/Library/PrivateFrameworks/WeatherDaemon.framework/weatherd") ||   /* D436 */
	     !strcmp(path,"/System/Library/PrivateFrameworks/SyncedDefaults.framework/Support/syncdefaultsd") ||   /* D437 */
	     !strcmp(path,"/System/Library/CoreServices/SpringBoard.app/SpringBoard"));
	if (!meizu21_system_app_path(path) && !meizu_ui) return ENOPOLICY;
	if (meizu_ui) permissions |= 2; /* dyld1042: ALLOW_PATH_VARS; no failed-insert allowance */
	error = copyout(&permissions, request.output, sizeof(permissions));
	if (!error) {
		char name[32];
		proc_name(proc_pid(p), name, sizeof(name));
		printf("MEIZU21 DYLD PATH: %s permissions=%llu\n", name, permissions);
	}
	return error;
}

static const struct mac_policy_ops sweet_amfi_mac_ops = {
	.mpo_vnode_check_signature = sweet_amfi_vnode_check_signature,
	.mpo_policy_syscall = sweet_amfi_syscall,
};

/*
 * Privileges for non-root processes come from MAC policies (priv_check_cred
 * -> mac_priv_grant); on iOS Sandbox/AMFI grant them. Without a grant UIKit
 * apps die in CoreAnimation setup: work_interval_create(CA_CLIENT) needs
 * PRIV_WORK_INTERVAL ("Failed to create work interval", SpringBoard).
 * Grant that one; log the first denial of each other privilege per process.
 */
#define SWEET_PRIV_LOG_MAX      64
static struct {
	int  priv;
	char name[20];
} sweet_priv_logged[SWEET_PRIV_LOG_MAX];
static int sweet_priv_logged_count;

static int
sweet_sandbox_priv_grant(kauth_cred_t cred __unused, int priv)
{
	if (priv == PRIV_WORK_INTERVAL) {
		return 0;
	}
	char name[20];
	proc_selfname(name, sizeof(name));
	for (int i = 0; i < sweet_priv_logged_count; i++) {
		if (sweet_priv_logged[i].priv == priv &&
		    strncmp(sweet_priv_logged[i].name, name, sizeof(name)) == 0) {
			return EPERM;
		}
	}
	if (sweet_priv_logged_count < SWEET_PRIV_LOG_MAX) {
		sweet_priv_logged[sweet_priv_logged_count].priv = priv;
		strlcpy(sweet_priv_logged[sweet_priv_logged_count].name, name, sizeof(name));
		sweet_priv_logged_count++;
		printf("SWEET Sandbox: %s privilege %d denied\n", name, priv);
	}
	return EPERM;
}

static const struct mac_policy_ops sweet_sandbox_mac_ops = {
	.mpo_policy_syscall = sweet_sandbox_syscall,
	.mpo_priv_grant = sweet_sandbox_priv_grant,
};

static struct mac_policy_conf sweet_sandbox_mac_conf = {
	.mpc_name = "Sandbox",
	.mpc_fullname = "SWEET permissive sandbox stand-in",
	.mpc_ops = &sweet_sandbox_mac_ops,
};

static mac_policy_handle_t sweet_sandbox_mac_handle;

static struct mac_policy_conf sweet_amfi_mac_conf = {
	.mpc_name = "AMFI",
	.mpc_fullname = "SWEET built-in Mobile File Integrity",
	.mpc_ops = &sweet_amfi_mac_ops,
};

static mac_policy_handle_t sweet_amfi_mac_handle;

/* Called from bsd_init once MAC policies can register, before any exec. */
void sweet_amfi_policy_register(void);

void
sweet_amfi_policy_register(void)
{
	int error = mac_policy_register(&sweet_amfi_mac_conf, &sweet_amfi_mac_handle, NULL);
	printf("SWEET AMFI: platform binary policy %s (%d)\n",
	    error ? "NOT registered" : "registered", error);
	error = mac_policy_register(&sweet_sandbox_mac_conf, &sweet_sandbox_mac_handle, NULL);
	printf("SWEET Sandbox: permissive policy %s (%d)\n",
	    error ? "NOT registered" : "registered", error);
}
#endif /* ARM64_BOARD_CONFIG_SWEET */

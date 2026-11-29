/* SPDX-License-Identifier: APSL-2.0
 * Houji's DSI0/n3 panel and CoreBrightness service. Hardware transactions
 * run on their own timer/work loop; latest request wins during a fade.
 * OS interface references: UniXNU-sheng AppleARMBacklight.cpp and
 * data-a-live 0137/0139/0263. See docs/upstream-features.md for revisions.
 */
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSCollectionIterator.h>
// Cached facts survive message-ring wrap. Snapshot readers never touch DSI
// or acquire the backlight work loop, including during recovery shutdown.
namespace MeizuBacklightTrace {
enum Field { Stage, Failure, Registered, Requests, Rejected, Grants, Conforms,
    Requested, Applied, Measured, Control, Status, Interrupt, Fifo, ReadCount, Packet,
    AckError, RequestFields, BrightnessKind, FadeKind, RawBrightnessLo,
    RawBrightnessHi, RawFadeLo, RawFadeHi, Count };
static unsigned values[Count];
static void set(Field field,unsigned value){__atomic_store_n(&values[field],value,__ATOMIC_RELAXED);}
static void bump(Field field){__atomic_fetch_add(&values[field],1u,__ATOMIC_RELAXED);}
}
extern "C" unsigned meizu21_backlight_snapshot(char *out,unsigned capacity) {
    if(!out || !capacity)return 0;
    using namespace MeizuBacklightTrace;
    unsigned v[Count];for(unsigned i=0;i<Count;++i)v[i]=__atomic_load_n(&values[i],__ATOMIC_RELAXED);
    int n=snprintf(out,capacity,
        "MEIZU BACKLIGHT SNAPSHOT: stage=%u failure=%u registered=%u requests=%u rejected=%u grants=%u conforms=%u requested=%u last-level=%u boot-measured=%u\n"
        "MEIZU BACKLIGHT DSI: ctrl=%x status=%x irq=%x fifo=%x read-count=%x packet=%x ack-error=%x; cached observations\n"
        "MEIZU BACKLIGHT INPUT: fields=%u brightness-kind=%u raw=%x:%x fade-kind=%u raw=%x:%x; kind 1=number 2=value-dictionary 3=other\n",
        v[Stage],v[Failure],v[Registered],v[Requests],v[Rejected],v[Grants],v[Conforms],v[Requested],v[Applied],v[Measured],
        v[Control],v[Status],v[Interrupt],v[Fifo],v[ReadCount],v[Packet],v[AckError],
        v[RequestFields],v[BrightnessKind],v[RawBrightnessHi],v[RawBrightnessLo],
        v[FadeKind],v[RawFadeHi],v[RawFadeLo]);
    return n>0?((unsigned)n<capacity?(unsigned)n:capacity-1):0;
}
#include "MeizuBacklightProtocol.h"
extern "C" { volatile uint32_t meizu21_panel_off_enabled=1; } /* D442: serial "paneloff on|off" */
/* D443: sleep-in after the screen has been off this many seconds (0 = never); serial "panelsleep N" */
extern "C" { volatile uint32_t meizu21_panel_sleep_s=30,meizu21_panel_pps_resend=0;
 volatile uint32_t meizu21_panel_mode_packet=0,meizu21_panel_mode_seq=0,meizu21_panel_asleep=0,meizu21_panel_lit=1,meizu21_panel_sleeps=0,meizu21_panel_wakes=0; }
class MeizuBacklight : public IOService {
    OSDeclareDefaultStructors(MeizuBacklight)
    IOWorkLoop *loop=nullptr;
    IOTimerEventSource *timer=nullptr;
    IOMemoryMap *map=nullptr;
    uintptr_t base=0;
    Meizu21DsiCommand command={};
    uint64_t request=0,fadeStart=0,fadeDuration=0,readbackDeadline=0;
    unsigned from=0,to=0,current=0,written=~0u,sending=0,stage=0;
    bool failed=false,displayOn=true;
    uint32_t panelWant=1,readRequest=0;int panelOn=1,panelSending=-1;bool panelAsleep=false,readWait=false;uint64_t panelOffAt=0,waitUntil=0,readDeadline=0; /* D442/D443 */
    /* DCS short writes: 0x28 display off, 0x29 display on, 0x10 sleep in, 0x11 sleep out; 4 = read 0x0A power mode */
    bool panelCommand(int op,uint64_t t) {
        static const uint32_t words[5]={0x80050028u,0x80050029u,0x80050010u,0x80050011u,0xa006000au};
        if(!command.begin(&words[op],1,t,op==4)){timer->setTimeoutMS(2);return false;}   /* DSI busy: keep trying, never latch a failure */
        panelSending=op;timer->setTimeoutMS(1);return true;
    }
    void panelDone(int op,uint64_t t) {
        if(op==0){panelOn=0;panelOffAt=t;meizu21_panel_lit=0;IOLog("MEIZU PANEL: D442 display off sent\n");}
        else if(op==1){panelOn=1;meizu21_panel_lit=1;IOLog("MEIZU PANEL: D442 display on sent\n");}
        else if(op==2){panelAsleep=true;meizu21_panel_asleep=1;++meizu21_panel_sleeps;waitUntil=t+120000;IOLog("MEIZU PANEL: D443 sleep in sent\n");}
        else if(op==3){panelAsleep=false;meizu21_panel_asleep=0;++meizu21_panel_wakes;waitUntil=t+120000;meizu21_panel_pps_resend=1;IOLog("MEIZU PANEL: D443 sleep out sent\n");}
        else {readWait=true;readDeadline=t+50000;}
    }
    unsigned savedFraction=0;
    void observe() {
        using namespace MeizuBacklightTrace;
        set(Stage,stage);
        if(!base)return;
        set(Control,read(this,4));set(Status,read(this,8));
        set(Interrupt,read(this,0x110));set(Fifo,read(this,0x15c));
        set(ReadCount,read(this,0x1d4));set(Packet,read(this,0x6c));set(AckError,read(this,0x68));
    }
    // Failure codes: map/mode=1, workloop=2, maximum-return command=3,
    // command completion=4, read submission=5, response timeout/error=6,
    // brightness submission=7. Do not retry an uncertain FIFO transaction.
    void fail(unsigned reason) {
        observe();MeizuBacklightTrace::set(MeizuBacklightTrace::Failure,reason);
        __atomic_store_n(&failed,true,__ATOMIC_RELEASE);
        setProperty("BacklightWriteFailed",true);
    }
    static uint64_t now(){uint64_t ns=0;absolutetime_to_nanoseconds(mach_absolute_time(),&ns);return ns/1000;}
    static uint32_t read(void *ctx,unsigned off) {
        auto *s=static_cast<MeizuBacklight *>(ctx);
        uint32_t v=*(volatile uint32_t *)(s->base+off);
        __asm__ volatile("dmb oshld" ::: "memory");return v;
    }
    static void write(void *ctx,unsigned off,uint32_t v) {
        auto *s=static_cast<MeizuBacklight *>(ctx);
        __asm__ volatile("dmb oshst" ::: "memory");
        *(volatile uint32_t *)(s->base+off)=v;
        __asm__ volatile("dsb osh" ::: "memory");
    }
    void publish(unsigned value) {
        OSDictionary *b=OSDictionary::withCapacity(3),*p=OSDictionary::withCapacity(1);
        OSNumber *min=OSNumber::withNumber(0ULL,32),*max=OSNumber::withNumber((uint64_t)HBL_SCALE,32),*v=OSNumber::withNumber(value,32);
        if(b && p && min && max && v){b->setObject("min",min);b->setObject("max",max);b->setObject("value",v);p->setObject("brightness",b);setProperty("IODisplayParameters",p);}
        OSSafeReleaseNULL(b);OSSafeReleaseNULL(p);OSSafeReleaseNULL(min);OSSafeReleaseNULL(max);OSSafeReleaseNULL(v);
    }
    void publishFirst(unsigned level,bool measured) {
        current=from=to=meizu21BacklightFraction(level);written=level;
        publish(current);setProperty("BootBrightnessMeasured",measured);
        setProperty("backlight-control",true);registerService();
        MeizuBacklightTrace::set(MeizuBacklightTrace::Registered,1);
        MeizuBacklightTrace::set(MeizuBacklightTrace::Measured,measured);
        MeizuBacklightTrace::set(MeizuBacklightTrace::Applied,level);observe();
        IOLog("MEIZU BACKLIGHT: M2461 DSI0, normal range 0..%u, initial=%u measured=%u\n",HBL_MAX,level,measured);
    }
    static void tick(OSObject *owner,IOTimerEventSource *) {
        auto *s=static_cast<MeizuBacklight *>(owner);uint64_t t=now();
        if(__atomic_load_n(&s->failed,__ATOMIC_ACQUIRE))return;
        if(s->stage==4){
            uint32_t control=read(s,0x1d4);unsigned level=0;
            if((read(s,0x110)&(1u<<24)) || ((control>>16)<4 && t>=s->readbackDeadline)) {
                s->fail(6);
                IOLog("MEIZU BACKLIGHT: panel readback failed; further writes disabled\n");return;
            }
            if((control>>16)<4){s->timer->setTimeoutMS(1);return;}
            bool valid=meizu21BacklightReadback(control,read(s,0x6c),&level);
            s->stage=3;s->publishFirst(valid?level:858,valid);return;
        }
        if(s->command.pending) {
            int result=s->command.poll(t);
            if(!result){s->timer->setTimeoutMS(1);return;}
            if(result<0){s->fail(4);IOLog("MEIZU BACKLIGHT: DSI command failed; further writes disabled\n");return;}
            if(s->stage==1){
                s->stage=2;
                if(!s->command.readBrightness(t)){s->fail(5);return;}
                s->observe();
                s->timer->setTimeoutMS(1);return;
            }
            if(s->stage==2){
                // Wait for a fresh complete packet, not a fixed BTA latency.
                s->stage=4;s->observe();s->readbackDeadline=t+50000;s->timer->setTimeoutMS(1);return;
            } else if(s->panelSending>=0){const int op=s->panelSending;s->panelSending=-1;s->panelDone(op,t);}
            else {s->written=s->sending;s->setProperty("AppliedPanelLevel",s->written,32);MeizuBacklightTrace::set(MeizuBacklightTrace::Applied,s->written);}
        }
        if(s->waitUntil){if(t<s->waitUntil){s->timer->setTimeoutMS(5);return;}s->waitUntil=0;}
        if(s->readWait){ /* a panel that does not answer is reported, it never disables the backlight */
            const uint32_t control=read(s,0x1d4);
            if((control>>16)<4 && t<s->readDeadline){s->timer->setTimeoutMS(1);return;}
            s->readWait=false;meizu21_panel_mode_packet=(control>>16)>=4?read(s,0x6c):0;++meizu21_panel_mode_seq;
            IOLog("MEIZU PANEL: D443 power-mode packet %08x control %x\n",meizu21_panel_mode_packet,control);
        }
        if(s->stage==3){
            const bool want=__atomic_load_n(&s->panelWant,__ATOMIC_ACQUIRE)!=0;
            if(want && s->panelAsleep){(void)s->panelCommand(3,t);return;}
            if(want && !s->panelOn){(void)s->panelCommand(1,t);return;}
            if(__atomic_exchange_n(&s->readRequest,0u,__ATOMIC_ACQ_REL)){if(!s->panelCommand(4,t))__atomic_store_n(&s->readRequest,1u,__ATOMIC_RELEASE);return;}
        }
        uint64_t r=__atomic_exchange_n(&s->request,0ull,__ATOMIC_ACQ_REL);
        if(r>>63){s->from=s->current;s->to=(unsigned)((r>>32)&0x1ffff);s->fadeStart=t;s->fadeDuration=(uint32_t)r;}
        s->current=meizu21BacklightFade(s->from,s->to,t-s->fadeStart,s->fadeDuration);
        unsigned level=meizu21BacklightLevel(s->current);
        if(level!=s->written) {
            s->sending=level;
            if(!s->command.brightness(level,t)){s->fail(7);return;}
            s->timer->setTimeoutMS(1);return;
        }
        if(s->current!=s->to || __atomic_load_n(&s->request,__ATOMIC_ACQUIRE)){s->timer->setTimeoutMS(16);return;}
        if(s->stage==3 && !s->current && !s->written && meizu21_panel_off_enabled && !__atomic_load_n(&s->panelWant,__ATOMIC_ACQUIRE)){
            if(s->panelOn){(void)s->panelCommand(0,t);return;}
            const uint32_t after=meizu21_panel_sleep_s;
            if(!s->panelAsleep && after){if(t-s->panelOffAt>=after*1000000ull)(void)s->panelCommand(2,t);else s->timer->setTimeoutMS(500);}
        }
    }
public:
    /* D443: leave sleep before the first frame is pushed (a sleeping panel gives no tearing-effect signal) */
    void prepareWake(){__atomic_store_n(&panelWant,1u,__ATOMIC_RELEASE);if(timer)timer->setTimeoutUS(1);}
    void readMode(){__atomic_store_n(&readRequest,1u,__ATOMIC_RELEASE);if(timer)timer->setTimeoutUS(1);}
    bool power(bool on) {
        if(__atomic_load_n(&failed,__ATOMIC_ACQUIRE))return false;
        displayOn=on;__atomic_store_n(&panelWant,on?1u:0u,__ATOMIC_RELEASE);
        unsigned level=on?(savedFraction?savedFraction:meizu21BacklightFraction(858)):0;
        __atomic_store_n(&request,(1ull<<63)|((uint64_t)level<<32),__ATOMIC_RELEASE);
        timer->setTimeoutUS(1);
        setProperty("DisplayPowerState",on?1u:0u,32);
        IOLog("MEIZU PANEL: display request=%u brightness=%u; DCS51, no DSI power collapse\n",on,level);
        return true;
    }
    static OSNumber *numberValue(OSObject *object,unsigned *kind) {
        *kind=object?3:0;
        if(auto *n=OSDynamicCast(OSNumber,object)){*kind=1;return n;}
        if(auto *d=OSDynamicCast(OSDictionary,object)) {
            if(auto *n=OSDynamicCast(OSNumber,d->getObject("value"))){*kind=2;return n;}
        }
        return nullptr;
    }
    static bool values(OSObject *object,unsigned *level,uint64_t *duration) {
        using namespace MeizuBacklightTrace;
        auto *d=OSDynamicCast(OSDictionary,object);
        set(RequestFields,d?d->getCount():0);
        unsigned bk=0,fk=0;
        auto *b=numberValue(d?d->getObject("brightness"):nullptr,&bk);
        auto *f=numberValue(d?d->getObject("FadePeriod"):nullptr,&fk);
        uint64_t raw=b?b->unsigned64BitValue():0,fade=f?f->unsigned64BitValue():0;
        set(BrightnessKind,bk);set(FadeKind,fk);
        set(RawBrightnessLo,(unsigned)raw);set(RawBrightnessHi,(unsigned)(raw>>32));
        set(RawFadeLo,(unsigned)fade);set(RawFadeHi,(unsigned)(fade>>32));
        // CoreBrightness may send a parameter dictionary's value and unrelated
        // display metadata alongside brightness. Only these two numeric keys
        // affect this service; never forward the dictionary to setProperties
        // on a superclass or copy arbitrary keys into the registry.
        if(!d || d->getCount()>16 || !b || raw>HBL_SCALE || (fk && !f))return false;
        if(fade>10u*65536u)return false;
        *level=b->unsigned32BitValue();*duration=fade*1000000/65536;return true;
    }
    bool start(IOService *provider) APPLE_KEXT_OVERRIDE {
        if(!IOService::start(provider))return false;
        IODeviceMemory *m=IODeviceMemory::withRange(0x0ae94000ULL,0x1000);
        map=m?m->map(kIOMapAnywhere|kIOMapInhibitCache):nullptr;if(m)m->release();
        base=map?map->getVirtualAddress():0;
        if(!base || (read(this,4)&5)!=5){fail(1);return false;}
        loop=IOWorkLoop::workLoop();timer=IOTimerEventSource::timerEventSource(this,&MeizuBacklight::tick);
        if(!loop || !timer || loop->addEventSource(timer)!=kIOReturnSuccess){fail(2);return false;}
        command.io={this,read,write};stage=1;uint32_t word=0x80370002u;
        if(!command.begin(&word,1,now())){fail(3);return false;}
        observe();
        timer->setTimeoutMS(1);return true;
    }
    IOReturn setProperties(OSObject *object) APPLE_KEXT_OVERRIDE {
        unsigned level=0;uint64_t duration=0;
        MeizuBacklightTrace::bump(MeizuBacklightTrace::Requests);
        if(!values(object,&level,&duration)){MeizuBacklightTrace::bump(MeizuBacklightTrace::Rejected);return kIOReturnBadArgument;}
        if(__atomic_load_n(&failed,__ATOMIC_ACQUIRE)){MeizuBacklightTrace::bump(MeizuBacklightTrace::Rejected);return kIOReturnNotReady;}
        if(level)savedFraction=level;
        if(!displayOn)level=0;
        MeizuBacklightTrace::set(MeizuBacklightTrace::Requested,level);
        __atomic_store_n(&request,(1ull<<63)|((uint64_t)level<<32)|duration,__ATOMIC_RELEASE);
        publish(level);timer->setTimeoutUS(1);return kIOReturnSuccess;
    }
    void stop(IOService *provider) APPLE_KEXT_OVERRIDE {
        __atomic_store_n(&failed,true,__ATOMIC_RELEASE);if(timer){timer->cancelTimeout();timer->disable();if(loop)loop->removeEventSource(timer);}IOService::stop(provider);
    }
    void free() APPLE_KEXT_OVERRIDE {
        OSSafeReleaseNULL(timer);OSSafeReleaseNULL(loop);OSSafeReleaseNULL(map);IOService::free();
    }
};
OSDefineMetaClassAndStructors(MeizuBacklight,IOService)
static MeizuBacklight *meizu21BacklightService;
// Only the user-space compatibility query is extended. The kernel retains
// the real metaclass; no copied vtable or unsafe AppleARMBacklight downcast.
extern "C" bool meizu21_backlight_conforms(const OSObject *object,const char *name) {
    bool matches=object && object==meizu21BacklightService && !strcmp(name,"AppleARMBacklight");
    if(matches)MeizuBacklightTrace::bump(MeizuBacklightTrace::Conforms);
    return matches;
}
extern "C" bool meizu21_backlight_allows_properties(IORegistryEntry *entry,OSObject *object) {
    if(!entry || entry!=meizu21BacklightService)return false;
    char process[32]={};proc_selfname(process,sizeof(process));
    unsigned level=0;uint64_t duration=0;
    bool allowed=!strcmp(process,"backboardd") && MeizuBacklight::values(object,&level,&duration);
    if(allowed)MeizuBacklightTrace::bump(MeizuBacklightTrace::Grants);
    else MeizuBacklightTrace::bump(MeizuBacklightTrace::Rejected);
    return allowed;
}
static void meizu21_backlight_start(IOService *provider) {
    unsigned enabled=1;PE_parse_boot_argn("meizu21_bl",&enabled,sizeof(enabled));if(!enabled || meizu21BacklightService)return;
    auto *s=new MeizuBacklight;
    if(!s)return;
    if(!s->init()){s->release();return;}
    if(!s->attach(provider)){s->release();return;}
    meizu21BacklightService=s;
    if(!s->start(provider)){meizu21BacklightService=nullptr;s->stop(provider);s->detach(provider);s->release();IOLog("MEIZU BACKLIGHT: command-mode handoff unavailable\n");return;}
    s->release();
}

static bool meizu_panel_power(bool on){return meizu21BacklightService && meizu21BacklightService->power(on);}
static void meizu_panel_prepare_wake(void){if(meizu21BacklightService)meizu21BacklightService->prepareWake();}
extern "C" void meizu21_panel_read_mode(void){if(meizu21BacklightService)meizu21BacklightService->readMode();}

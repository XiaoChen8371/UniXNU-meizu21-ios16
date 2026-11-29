/* scdump: the network configuration's view (SCDynamicStore keys about services, interfaces and the global IPv4/DNS state), to the kernel log. */
#include <CoreFoundation/CoreFoundation.h>
#include <dlfcn.h>
typedef const void *SCStoreRef;
static SCStoreRef (*pCreate)(CFAllocatorRef,CFStringRef,void*,void*);
static CFPropertyListRef (*pCopyValue)(SCStoreRef,CFStringRef);
static CFArrayRef (*pCopyKeys)(SCStoreRef,CFStringRef);
#include <stdio.h>
#include <string.h>
#include <stdarg.h>
#include <sys/sysctl.h>
static void klog(const char *t){sysctlbyname("kern.meizu_ui_log",NULL,NULL,t,strlen(t)+1);}
static void say(const char *tag,CFTypeRef o){
 CFStringRef d=o?CFCopyDescription(o):NULL;char buf[2600];
 if(!d||!CFStringGetCString(d,buf,sizeof buf,kCFStringEncodingUTF8)){char m[120];snprintf(m,sizeof m,"SCDUMP: %s = (none)",tag);klog(m);if(d)CFRelease(d);return;}
 for(char *c=buf;*c;c++)if(*c=='\n'||*c=='\t')*c=' ';
 char sq[600];int n=0;for(char *c=buf;*c;c++){if(*c==' '&&n&&sq[n-1]==' ')continue;if(n<(int)sizeof sq-1)sq[n++]=*c;}sq[n]=0;
 size_t len=strlen(sq);char m[250];
 for(size_t i=0;i<len&&i<1100;i+=170){snprintf(m,sizeof m,"SCDUMP: %s%s%.170s",i?"... ":tag," = ",sq+i);if(i)snprintf(m,sizeof m,"SCDUMP: ... %.170s",sq+i);klog(m);}
 CFRelease(d);
}
static void key(SCStoreRef s,const char *k){CFStringRef ks=CFStringCreateWithCString(NULL,k,kCFStringEncodingUTF8);CFPropertyListRef v=pCopyValue(s,ks);say(k,v);if(v)CFRelease(v);CFRelease(ks);}
int main(void){
 SCStoreRef s=pCreate(NULL,CFSTR("scdump"),NULL,NULL);if(!s){klog("SCDUMP: no dynamic store");return 0;}
 key(s,"State:/Network/Global/IPv4");key(s,"State:/Network/Global/DNS");key(s,"Setup:/Network/Global/IPv4");
 key(s,"State:/Network/Interface");key(s,"State:/Network/Interface/en0/Link");key(s,"State:/Network/Interface/en0/AirPort");key(s,"State:/Network/Interface/en0/IPv4");
 const char *pats[]={"(State|Setup):/Network/Service/[^/]+","State:/Network/Service/[^/]+/(IPv4|DNS|Proxies|DHCP)","Setup:/Network/Service/[^/]+/Interface"};
 for(unsigned p=0;p<3;p++){
  CFStringRef ps=CFStringCreateWithCString(NULL,pats[p],kCFStringEncodingUTF8);CFArrayRef keys=pCopyKeys(s,ps);CFRelease(ps);
  if(!keys){char m[100];snprintf(m,sizeof m,"SCDUMP: no keys for %.60s",pats[p]);klog(m);continue;}
  for(CFIndex i=0;i<CFArrayGetCount(keys)&&i<10;i++){CFStringRef k=CFArrayGetValueAtIndex(keys,i);char kb[200];if(CFStringGetCString(k,kb,sizeof kb,kCFStringEncodingUTF8))key(s,kb);}
  CFRelease(keys);
 }
 CFRelease(s);return 0;}

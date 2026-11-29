/* netprobe: what the phone's network looks like from user space (address, default route, DNS, TCP), reported to the kernel log. */
#include <stdio.h>
#include <string.h>
#include <stdarg.h>
#include <stdlib.h>
#include <unistd.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/types.h>
#include <sys/socket.h>
#include <sys/sysctl.h>
#include <sys/time.h>
#include <net/if.h>
#define RTF_GATEWAY 0x2
#define RTAX_DST 0
#define RTAX_GATEWAY 1
#define RTAX_MAX 8
#define NET_RT_DUMP 1
#define PF_ROUTE_ AF_ROUTE
struct rt_msghdr{unsigned short rtm_msglen;unsigned char rtm_version,rtm_type;unsigned short rtm_index;unsigned short pad;int rtm_flags;int rtm_addrs;int rtm_pid;int rtm_seq;int rtm_errno;int rtm_use;unsigned rtm_inits;unsigned rmx[14];};
#include <netinet/in.h>
#include <arpa/inet.h>
#include <netdb.h>
#include <ifaddrs.h>
static void klog(const char *fmt,...){char b[230];va_list ap;va_start(ap,fmt);vsnprintf(b,sizeof b,fmt,ap);va_end(ap);sysctlbyname("kern.meizu_ui_log",NULL,NULL,b,strlen(b)+1);}
static double now(void){struct timeval t;gettimeofday(&t,NULL);return t.tv_sec+t.tv_usec/1e6;}
#define RT_ROUNDUP(a) ((a)>0?(1+(((a)-1)|(sizeof(uint32_t)-1))):sizeof(uint32_t))
static int routes(void){
 int mib[6]={CTL_NET,PF_ROUTE,0,AF_INET,NET_RT_DUMP,0};size_t n=0;
 if(sysctl(mib,6,NULL,&n,NULL,0)<0){klog("NETPROBE: route dump size failed errno %d",errno);return 1;}
 char *buf=malloc(n+256);if(!buf)return 1;
 if(sysctl(mib,6,buf,&n,NULL,0)<0){klog("NETPROBE: route dump failed errno %d",errno);free(buf);return 1;}
 unsigned total=0,shown=0;int hasdef=0;
 for(char *p=buf;p<buf+n;){struct rt_msghdr *rtm=(struct rt_msghdr*)p;if(!rtm->rtm_msglen)break;total++;
  char *sa=(char*)(rtm+1);struct sockaddr *s[RTAX_MAX];memset(s,0,sizeof s);
  for(int i=0;i<RTAX_MAX;i++)if(rtm->rtm_addrs&(1<<i)){s[i]=(struct sockaddr*)sa;sa+=RT_ROUNDUP(s[i]->sa_len);}
  if(shown<8&&s[RTAX_DST]&&s[RTAX_DST]->sa_family==AF_INET){
   char d[20]="-",g[20]="-";struct sockaddr_in *di=(struct sockaddr_in*)s[RTAX_DST];inet_ntop(AF_INET,&di->sin_addr,d,sizeof d);
   if(s[RTAX_GATEWAY]&&s[RTAX_GATEWAY]->sa_family==AF_INET)inet_ntop(AF_INET,&((struct sockaddr_in*)s[RTAX_GATEWAY])->sin_addr,g,sizeof g);
   char ifn[16]="";if(rtm->rtm_index)if_indextoname(rtm->rtm_index,ifn);
   if(!strcmp(d,"0.0.0.0")&&(rtm->rtm_flags&RTF_GATEWAY))hasdef=1;
   if((rtm->rtm_flags&RTF_GATEWAY)||!strcmp(d,"0.0.0.0")){klog("NETPROBE: route dst %s gw %s if %s flags %x",d,g,ifn,rtm->rtm_flags);shown++;}
  }
  p+=rtm->rtm_msglen;}
 klog("NETPROBE: %u IPv4 routes in the table, default route %s",total,hasdef?"present":"MISSING");free(buf);return hasdef;
}

static void add_default(const char *addr,const char *mask){
 struct in_addr a,m;if(!inet_pton(AF_INET,addr,&a)||!inet_pton(AF_INET,mask,&m))return;
 struct in_addr gw;gw.s_addr=(a.s_addr&m.s_addr)|htonl(1);
 int fd=socket(PF_ROUTE,SOCK_RAW,0);if(fd<0){klog("NETPROBE: routing socket failed errno %d",errno);return;}
 struct{struct rt_msghdr h;struct sockaddr_in dst,gw,mask;}msg;memset(&msg,0,sizeof msg);
 msg.h.rtm_msglen=sizeof msg;msg.h.rtm_version=5;msg.h.rtm_type=1;msg.h.rtm_flags=0x1|0x2|0x800;msg.h.rtm_addrs=1|2|4;msg.h.rtm_pid=getpid();msg.h.rtm_seq=1;
 msg.dst.sin_len=msg.gw.sin_len=msg.mask.sin_len=sizeof(struct sockaddr_in);msg.dst.sin_family=msg.gw.sin_family=msg.mask.sin_family=AF_INET;msg.gw.sin_addr=gw;
 ssize_t w=write(fd,&msg,sizeof msg);char g[20];inet_ntop(AF_INET,&gw,g,sizeof g);
 klog("NETPROBE: added a default route via %s: write %ld errno %d",g,(long)w,w<0?errno:0);close(fd);
}
static int tcp(const struct sockaddr_in *to,const char *host,const char *tag){
 int fd=socket(AF_INET,SOCK_STREAM,0);if(fd<0)return -1;fcntl(fd,F_SETFL,O_NONBLOCK);
 double t0=now();int r=connect(fd,(const struct sockaddr*)to,sizeof *to);
 if(r<0&&errno==EINPROGRESS){struct pollfd pf={fd,POLLOUT,0};r=poll(&pf,1,6000)>0?0:-1;if(r==0){int e=0;socklen_t l=sizeof e;getsockopt(fd,SOL_SOCKET,SO_ERROR,&e,&l);if(e){errno=e;r=-1;}}else errno=ETIMEDOUT;}
 if(r<0){klog("NETPROBE: %s connect failed errno %d after %.2f s",tag,errno,now()-t0);close(fd);return -1;}
 char req[160];snprintf(req,sizeof req,"GET /hotspot-detect.html HTTP/1.0\r\nHost: %s\r\nUser-Agent: CaptiveNetworkSupport\r\n\r\n",host);
 fcntl(fd,F_SETFL,0);struct timeval tv={6,0};setsockopt(fd,SOL_SOCKET,SO_RCVTIMEO,&tv,sizeof tv);
 send(fd,req,strlen(req),0);char b[96];ssize_t k=recv(fd,b,sizeof b-1,0);
 if(k>0){b[k]=0;for(char*c=b;*c;c++)if(*c=='\r'||*c=='\n'){*c=0;break;}klog("NETPROBE: %s connected in %.2f s, reply: %s",tag,now()-t0,b);}
 else klog("NETPROBE: %s connected in %.2f s, no reply (errno %d)",tag,now()-t0,errno);
 close(fd);return 0;
}
int main(void){
 struct ifaddrs *ifa=NULL;char addr[24]="none";
 if(!getifaddrs(&ifa)){for(struct ifaddrs *i=ifa;i;i=i->ifa_next)if(i->ifa_addr&&i->ifa_addr->sa_family==AF_INET&&!strcmp(i->ifa_name,"en0")){
   char m[20]="";inet_ntop(AF_INET,&((struct sockaddr_in*)i->ifa_addr)->sin_addr,addr,sizeof addr);inet_ntop(AF_INET,&((struct sockaddr_in*)i->ifa_netmask)->sin_addr,m,sizeof m);klog("NETPROBE: en0 %s mask %s flags %x",addr,m,i->ifa_flags);}
  freeifaddrs(ifa);}
 if(!strcmp(addr,"none")){klog("NETPROBE: en0 has no IPv4 address");return 0;}
 if(!routes()){char mk[20]="255.255.255.0";struct ifaddrs *f2=NULL;if(!getifaddrs(&f2)){for(struct ifaddrs *i=f2;i;i=i->ifa_next)if(i->ifa_addr&&i->ifa_addr->sa_family==AF_INET&&!strcmp(i->ifa_name,"en0"))inet_ntop(AF_INET,&((struct sockaddr_in*)i->ifa_netmask)->sin_addr,mk,sizeof mk);freeifaddrs(f2);}add_default(addr,mk);}
 struct sockaddr_in a1;memset(&a1,0,sizeof a1);a1.sin_family=AF_INET;a1.sin_len=sizeof a1;a1.sin_port=htons(80);inet_pton(AF_INET,"17.253.144.10",&a1.sin_addr);   /* an Apple address, by number */
 tcp(&a1,"captive.apple.com","tcp 17.253.144.10:80 (no DNS)");
 struct addrinfo hints,*res=NULL;memset(&hints,0,sizeof hints);hints.ai_family=AF_INET;hints.ai_socktype=SOCK_STREAM;
 double t0=now();int g=getaddrinfo("captive.apple.com","80",&hints,&res);
 if(g||!res){klog("NETPROBE: DNS captive.apple.com failed: %s (%.2f s)",gai_strerror(g),now()-t0);return 0;}
 char ip[20];inet_ntop(AF_INET,&((struct sockaddr_in*)res->ai_addr)->sin_addr,ip,sizeof ip);klog("NETPROBE: DNS captive.apple.com -> %s in %.2f s",ip,now()-t0);
 tcp((struct sockaddr_in*)res->ai_addr,"captive.apple.com","tcp captive.apple.com:80");
 freeaddrinfo(res);return 0;}

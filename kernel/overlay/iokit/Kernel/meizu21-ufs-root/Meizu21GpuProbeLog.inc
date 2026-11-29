/* SPDX-License-Identifier: MIT
 * Read only fixed diagnostic paths with their expected owners. Never hold the GPU gate
 * during filesystem I/O. Dump only after the real GPU reset/halt boundary.
 */
#ifndef MEIZU21_GPU_PROBE_LOG_INC
#define MEIZU21_GPU_PROBE_LOG_INC
#include <sys/vnode.h>
#include <sys/uio.h>
static char gMeizu21ProbeLog[32769];
static int meizu21ProbeRead(const char*path,unsigned capacity,unsigned*used,unsigned requiredUid=0){
 *used=0;if(!capacity || capacity>sizeof(gMeizu21ProbeLog)-1)return EINVAL;
 vnode_t vp=nullptr;vfs_context_t ctx=vfs_context_kernel();if(!ctx)return ENXIO;
 int e=vnode_lookup(path,VNODE_LOOKUP_NOFOLLOW,&vp,ctx);if(e)return e;
 struct vnode_attr attr;VATTR_INIT(&attr);VATTR_WANTED(&attr,va_uid);VATTR_WANTED(&attr,va_data_size);
 e=vnode_getattr(vp,&attr,ctx);
 if(!e && (!vnode_isreg(vp) || !VATTR_IS_SUPPORTED(&attr,va_uid) || !VATTR_IS_SUPPORTED(&attr,va_data_size) || attr.va_uid!=requiredUid || attr.va_data_size>65536))e=EINVAL;
 if(!e){unsigned n=attr.va_data_size<capacity?(unsigned)attr.va_data_size:capacity;int residual=0;
  if(n)e=vn_rdwr(UIO_READ,vp,gMeizu21ProbeLog,n,0,UIO_SYSSPACE,0,vfs_context_ucred(ctx),&residual,vfs_context_proc(ctx));
  if(!e && residual>=0 && (unsigned)residual<=n){*used=n-residual;gMeizu21ProbeLog[*used]=0;}else if(!e)e=EIO;
 }
 vnode_put(vp);return e;
}
static bool meizu21ProbeContains(unsigned used,const char*needle){
 size_t n=strlen(needle);if(!n || n>used)return false;
 for(unsigned i=0;i<=used-n;i++)if(!memcmp(gMeizu21ProbeLog+i,needle,n))return true;
 return false;
}
static unsigned meizu21ProbeLogState(void){
 unsigned used=0;if(meizu21ProbeRead("/private/var/ngpu/logs/adrenometalprobe.jsonl",32768,&used) || !used)return 0;
 if(meizu21ProbeContains(used,"\"pass\":false"))return 2;
 if(meizu21ProbeContains(used,"\"stage\":\"complete\""))return 1;
 return 0;
}
static void meizu21ProbeLogDump(void){
 const char*paths[]={"/private/var/ngpu/logs/adrenometalprobe.jsonl","/private/var/ngpu/logs/adrenometalprobe.stderr.log"};
 for(unsigned which=0;which<2;which++){
  unsigned used=0;int e=meizu21ProbeRead(paths[which],which?8192:32768,&used);
  IOLog("MEIZU21 PROBE FILE: which=%u read-error=%d bytes=%u; fixed regular root-owned path, no-follow\n",which,e,used);if(e)continue;
  for(unsigned at=0;at<used;){unsigned count=0;while(at+count<used && count<480 && gMeizu21ProbeLog[at+count]!='\n')++count;
   IOLog("MEIZU21 PROBE %s: %.*s\n",which?"STDERR":"JSON",count,gMeizu21ProbeLog+at);at+=count;if(at<used && gMeizu21ProbeLog[at]=='\n')++at;
  }
 }
}
static void meizu21WallpaperLogDump(void){
 unsigned used=0;int e=meizu21ProbeRead("/private/var/mobile/Library/Logs/UniXNU-wallpaper.log",8192,&used,501);
 IOLog("MEIZU21 WALLPAPER FILE: read-error=%d bytes=%u; fixed regular mobile-owned path, no-follow, after actual GPU isolation\n",e,used);
 if(e)return;
 for(unsigned at=0;at<used;){unsigned count=0;while(at+count<used && count<480 && gMeizu21ProbeLog[at+count]!='\n')++count;
  IOLog("MEIZU21 WALLPAPER: %.*s\n",count,gMeizu21ProbeLog+at);at+=count;if(at<used && gMeizu21ProbeLog[at]=='\n')++at;}
}
static void meizu21KeyboardLogDump(void){
 const char*paths[]={"/private/var/mobile/Library/Logs/Meizu21Keyboard-v18-Preferences.log","/private/var/mobile/Library/Logs/Meizu21Keyboard-v18-Spotlight.log","/private/var/mobile/Library/Logs/Meizu21Keyboard-v18-SpringBoard.log"};
 const char*hosts[]={"Preferences-v18","Spotlight-v18","SpringBoard-v18"};
 for(unsigned which=0;which<3;which++){
  unsigned used=0;int e=meizu21ProbeRead(paths[which],32768,&used,501);
  IOLog("MEIZU21 KEYBOARD FILE: host=%s read-error=%d bytes=%u; fixed mobile-owned geometry log, no-follow, after actual GPU isolation; append history may include earlier boots\n",hosts[which],e,used);
  if(e)continue;
  unsigned at=used>8192?used-8192:0;
  if(at){while(at<used && gMeizu21ProbeLog[at]!='\n')++at;if(at<used)++at;}
  for(;at<used;){unsigned count=0;while(at+count<used && count<480 && gMeizu21ProbeLog[at+count]!='\n')++count;
   IOLog("MEIZU21 KEYBOARD %s: %.*s\n",hosts[which],count,gMeizu21ProbeLog+at);at+=count;if(at<used && gMeizu21ProbeLog[at]=='\n')++at;
  }
 }
}
#endif

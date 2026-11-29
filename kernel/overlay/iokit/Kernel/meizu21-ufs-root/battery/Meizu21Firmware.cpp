// SPDX-License-Identifier: BSD-2-Clause-Patent
// The pinned UniXNU-sheng FAT/split-MDT path, with a bounded houji-only UFS
// backend, explicit allocation checks and no VFS/alternate-slot fallback.
#include <IOKit/IOLib.h>
#include <libkern/libkern.h>
#include <sys/errno.h>
#include "Meizu21Firmware.h"
#include "FatVolume.h"
#include "QcomMdt.h"

namespace {
struct Volume {
    FatVolume fat;
    int (*rd)(uint64_t,uint32_t,void *);   /* D153: modem_a or rawdump */
    uint64_t bytes, cached;
    uint8_t block[4096];
};
struct Image {
    QcomMdtSplit split;
    FatFile pieces[QCOM_MDT_MAX_SEGMENTS];
};
// Only the ADSP worker calls these functions, from first open until close.
Volume *gVolume;
int partitionRead(void *context,uint64_t offset,void *to,size_t length) {
    Volume *v=static_cast<Volume *>(context);uint8_t *out=static_cast<uint8_t *>(to);
    if(offset>v->bytes || length>v->bytes-offset || (!to && length))return EINVAL;
    while(length) {
        uint64_t lba=offset/4096;size_t within=offset%4096;
        if(!within && length>=4096) {
            uint32_t blocks=length/4096>32?32:static_cast<uint32_t>(length/4096);
            if(!v->rd(lba,blocks,out))return EIO;
            size_t n=blocks*4096;out+=n;offset+=n;length-=n;
        } else {
            if(v->cached!=lba) {
                v->cached=UINT64_MAX;
                if(!v->rd(lba,1,v->block))return EIO;
                v->cached=lba;
            }
            size_t n=4096-within;if(n>length)n=length;
            memcpy(out,v->block+within,n);out+=n;offset+=n;length-=n;
        }
    }
    return 0;
}
int mountVolume() {
    if(gVolume)return 0;
    uint64_t blocks=0;
    if(!meizu21_modem_partition(&blocks))return ENXIO;
    if(!blocks || blocks>UINT64_MAX/4096)return EINVAL;
    Volume *v=static_cast<Volume *>(IOMalloc(sizeof(Volume)));
    if(!v)return ENOMEM;
    bzero(v,sizeof(*v));v->rd=meizu21_modem_read;v->bytes=blocks*4096;v->cached=UINT64_MAX;
    int rc=fat_mount(&v->fat,v->bytes,partitionRead,v);
    if(rc){IOFree(v,sizeof(*v));return EFTYPE;}
    gVolume=v;return 0;
}
Volume *gRawVolume;
int mountRaw() {
    if(gRawVolume)return 0;
    uint64_t blocks=0;
    if(!meizu21_rawdump_partition(&blocks))return ENXIO;
    if(!blocks || blocks>UINT64_MAX/4096)return EINVAL;
    Volume *v=static_cast<Volume *>(IOMalloc(sizeof(Volume)));
    if(!v)return ENOMEM;
    bzero(v,sizeof(*v));v->rd=meizu21_rawdump_read;v->bytes=blocks*4096;v->cached=UINT64_MAX;
    int rc=fat_mount(&v->fat,v->bytes,partitionRead,v);
    if(rc){IOFree(v,sizeof(*v));return EFTYPE;}
    gRawVolume=v;return 0;
}
int pieceRead(void *context,unsigned index,uint64_t offset,void *to,size_t length) {
    Image *m=static_cast<Image *>(context);
    if(index>=m->split.count)return EINVAL;
    return fat_read(&gVolume->fat,&m->pieces[index],offset,to,length);
}
}

extern "C" int meizu21_fw_open(const char *name,void **handle,uint64_t *size) {
    if(!name || !handle || !size || (strcmp(name,"adsp") && strcmp(name,"adsp_dtb")))return EINVAL;
    *handle=nullptr;*size=0;
    int rc=mountVolume();if(rc)return rc;
    Image *m=static_cast<Image *>(IOMalloc(sizeof(Image)));
    if(!m)return ENOMEM;
    bzero(m,sizeof(*m));char path[48];FatFile headers={};
    snprintf(path,sizeof(path),"image/%s.b00",name);
    rc=fat_open(&gVolume->fat,path,&headers);
    if(rc)rc=rc==FatNotFound?ENOENT:EIO;
    if(!rc && (headers.size<52 || headers.size>65536))rc=EFTYPE;
    uint8_t *bytes=nullptr;
    if(!rc) {bytes=static_cast<uint8_t *>(IOMalloc(headers.size));if(!bytes)rc=ENOMEM;}
    if(!rc && fat_read(&gVolume->fat,&headers,0,bytes,headers.size))rc=EIO;
    if(!rc && qcom_mdt_split(&m->split,bytes,headers.size))rc=EFTYPE;
    if(bytes)IOFree(bytes,headers.size);
    for(unsigned i=0;!rc && i<m->split.count;i++) {
        if(!m->split.piece[i].size)continue;
        snprintf(path,sizeof(path),"image/%s.b%02u",name,i);
        if(fat_open(&gVolume->fat,path,&m->pieces[i]))rc=ENOENT;
        else if(m->pieces[i].size!=m->split.piece[i].size)rc=EFTYPE;
    }
    if(rc){IOFree(m,sizeof(*m));return rc;}
    *handle=m;*size=m->split.size;return 0;
}
extern "C" int meizu21_fw_stat(const char *path,uint64_t *size) {
    if(!path || !size)return EINVAL;
    int rc=mountVolume();if(rc)return rc;
    FatFile file={};
    rc=fat_open(&gVolume->fat,path,&file);
    if(rc)return rc==FatNotFound?ENOENT:EIO;
    *size=file.size;return 0;
}
/* D112: a byte range of any file on modem_a (the Wi-Fi image/kiwi files are plain files, not split MDT images). */
extern "C" int meizu21_fw_read_path(const char *path,uint64_t offset,void *to,size_t length) {
    if(!path || (!to && length))return EINVAL;
    int rc=mountVolume();if(rc)return rc;
    FatFile file={};
    rc=fat_open(&gVolume->fat,path,&file);
    if(rc)return rc==FatNotFound?ENOENT:EIO;
    if(offset>file.size || length>file.size-offset)return EINVAL;
    return fat_read(&gVolume->fat,&file,offset,to,length)?EIO:0;
}
extern "C" int meizu21_fw_read(void *handle,uint64_t offset,void *to,size_t length) {
    if(!handle || (!to && length) || !gVolume)return EINVAL;
    Image *m=static_cast<Image *>(handle);
    return qcom_mdt_split_read(&m->split,pieceRead,m,offset,to,length)?EIO:0;
}
extern "C" void meizu21_fw_close(void *handle) {
    if(handle)IOFree(handle,sizeof(Image));
}

/* D153: files on the rawdump FAT volume (the Wi-Fi firmware copy) */
extern "C" int meizu21_raw_stat(const char *path,uint64_t *size) {
    if(!path || !size)return EINVAL;
    int rc=mountRaw();if(rc)return rc;
    FatFile file={};
    rc=fat_open(&gRawVolume->fat,path,&file);
    if(rc)return rc==FatNotFound?ENOENT:EIO;
    *size=file.size;return 0;
}
extern "C" int meizu21_raw_read_path(const char *path,uint64_t offset,void *to,size_t length) {
    if(!path || (!to && length))return EINVAL;
    int rc=mountRaw();if(rc)return rc;
    FatFile file={};
    rc=fat_open(&gRawVolume->fat,path,&file);
    if(rc)return rc==FatNotFound?ENOENT:EIO;
    if(offset>file.size || length>file.size-offset)return EINVAL;
    return fat_read(&gRawVolume->fat,&file,offset,to,length)?EIO:0;
}

/* D323: why can the Wi-Fi module not read ath12k/amss.bin from rawdump? Shows: does the GPT lookup find the partition, what mountRaw answers, the first sector
 * (a FAT boot sector starts with EB xx 90 or E9 and ends in 55 AA), and for each wanted file the answer of fat_open. Read-only. */
extern "C" void meizu21_raw_diag(void) {
    uint64_t blocks=0;
    const int found=meizu21_rawdump_partition(&blocks);
    IOLog("MEIZU RAWDIAG: partition lookup %d, %llu blocks of 4096\n",found,(unsigned long long)blocks);
    if(!found)return;
    static uint8_t sec[4096];
    const int rd=meizu21_rawdump_read(0,1,sec);
    IOLog("MEIZU RAWDIAG: first block read %d: %02x %02x %02x %02x %02x %02x %02x %02x | oem %.8s | sig@510 %02x %02x | bytes/sec %u sec/clus %u\n",rd,sec[0],sec[1],sec[2],sec[3],sec[4],sec[5],sec[6],sec[7],(const char *)sec+3,sec[510],sec[511],sec[11]|(sec[12]<<8),sec[13]);
    unsigned nz=0;for(unsigned i=0;i<4096;i++)if(sec[i])nz++;
    IOLog("MEIZU RAWDIAG: first block non-zero bytes %u\n",nz);
    gRawVolume=nullptr;   /* mount again from scratch so the answer is the current one (a leaked Volume only if an earlier mount succeeded) */
    const int mrc=mountRaw();
    IOLog("MEIZU RAWDIAG: mountRaw -> %d (0 ok, %d ENXIO, %d EFTYPE)\n",mrc,ENXIO,EFTYPE);
    if(mrc)return;
    static const char *const names[]={"ath12k","ath12k/amss.bin","ath12k/m3.bin","ath12k/board-2.bin","ath12k/regdb255.bin","ath12k/bdf255.bin","ath12k/amss20.bin"};
    for(unsigned i=0;i<sizeof names/sizeof names[0];i++){
        FatFile f={};const int rc=fat_open(&gRawVolume->fat,names[i],&f);
        IOLog("MEIZU RAWDIAG: %s -> %d (ok 0, not found %d, not dir %d, damaged %d) size %u dir %u\n",names[i],rc,FatNotFound,FatNotDirectory,FatDamaged,f.size,f.directory);
    }
}

/* D326: the ADSP image (modem_a image/adsp.b*, about 21 MB) holds the closed I2S hardware-endpoint code and its diagnostic messages. Print the printable strings that
 * mention the I2S path, with their image offsets, to learn the conditions under which the interface starts (frame sync, data, parameters). Read only. */
static bool adstrFind(const char *hay,const char *needle) {
    for(;*hay;++hay){const char *a=hay,*b=needle;while(*a && *b && *a==*b){++a;++b;}if(!*b)return true;}
    return false;
}
extern "C" void meizu21_adsp_strings(void) {
    void *h=nullptr;uint64_t size=0;
    const int rc=meizu21_fw_open("adsp",&h,&size);
    IOLog("MEIZU ADSTR: open %d size %llu\n",rc,(unsigned long long)size);
    if(rc||!h||!size)return;
    enum {kChunk=65536,kMax=320};
    uint8_t *buf=static_cast<uint8_t *>(IOMalloc(kChunk));
    if(!buf){meizu21_fw_close(h);return;}
    static const char *const pat[]={"i2s","lpaif","hw_ep","hwep","hw ep","mi2s","sd_line","ws_src","frame sync","frame_sync","word select","bit clock","bclk","lrclk","sclk","hw_intf","hwintf","intf_idx","starv","underrun"};
    char run[200],low[200];unsigned n=0;uint64_t start=0;
    static uint32_t seen[2048];unsigned ns=0,printed=0,hits=0,runs=0;
    for(uint64_t off=0;off<size;off+=kChunk) {
        const size_t len=size-off<kChunk?(size_t)(size-off):kChunk;
        if(meizu21_fw_read(h,off,buf,len)){IOLog("MEIZU ADSTR: read error at %llx\n",(unsigned long long)off);break;}
        for(size_t i=0;i<len;i++) {
            const uint8_t c=buf[i];
            if(c>=0x20 && c<0x7f) {if(!n)start=off+i;if(n<199)run[n++]=(char)c;continue;}
            if(n>=12) {
                runs++;run[n]=0;
                for(unsigned k=0;k<=n;k++)low[k]=(run[k]>='A'&&run[k]<='Z')?(char)(run[k]+32):run[k];
                bool hit=false;for(unsigned k=0;k<sizeof pat/sizeof pat[0]&&!hit;k++)if(adstrFind(low,pat[k]))hit=true;
                if(hit) {
                    hits++;
                    uint32_t hsh=2166136261u;for(unsigned k=0;k<n;k++)hsh=(hsh^(uint8_t)run[k])*16777619u;
                    bool dup=false;for(unsigned k=0;k<ns&&!dup;k++)if(seen[k]==hsh)dup=true;
                    if(!dup && printed<kMax) {
                        if(ns<2048)seen[ns++]=hsh;
                        IOLog("MEIZU ADSTR %llx: %.92s\n",(unsigned long long)start,run);
                        if(++printed%6==0)IOSleep(3);
                    }
                }
            }
            n=0;
        }
    }
    IOLog("MEIZU ADSTR: done, %u printable runs, %u hits, %u distinct printed\n",runs,hits,printed);
    IOFree(buf,kChunk);meizu21_fw_close(h);
}

/* D327: D326 found the I2S code of the ADSP image (hal_i2s_v4.c at 0x13095aa, capi_i2s at 0x13e144c, conn_proxy i2s_sink at 0x13d632c, hw_intf_cmn.c at 0x13df8e0) but only
 * the strings with its keywords; print every printable string of at least 10 characters in these byte ranges of the image (long ones in two lines). Read only. */
extern "C" void meizu21_adsp_ranges(void) {
    void *h=nullptr;uint64_t size=0;
    const int rc=meizu21_fw_open("adsp",&h,&size);
    IOLog("MEIZU ADRNG: open %d size %llu\n",rc,(unsigned long long)size);
    if(rc||!h||!size)return;
    static const uint64_t ranges[][2]={{0x1308000,0x130b000},{0x13d5800,0x13d8000},{0x13df800,0x13e0800},{0x13e0800,0x13e2000}};
    enum {kMax=520};
    uint8_t *buf=static_cast<uint8_t *>(IOMalloc(16384));
    if(!buf){meizu21_fw_close(h);return;}
    unsigned printed=0;
    for(unsigned r=0;r<sizeof ranges/sizeof ranges[0];r++) {
        IOLog("MEIZU ADRNG: range %llx-%llx\n",(unsigned long long)ranges[r][0],(unsigned long long)ranges[r][1]);
        char run[240];unsigned n=0;uint64_t start=0;
        for(uint64_t off=ranges[r][0];off<ranges[r][1] && off<size;off+=16384) {
            size_t len=16384;if(off+len>ranges[r][1])len=(size_t)(ranges[r][1]-off);if(off+len>size)len=(size_t)(size-off);
            if(meizu21_fw_read(h,off,buf,len)){IOLog("MEIZU ADRNG: read error at %llx\n",(unsigned long long)off);break;}
            for(size_t i=0;i<=len;i++) {
                const int c=i<len?buf[i]:0;
                if(c>=0x20 && c<0x7f) {if(!n)start=off+i;if(n<239)run[n++]=(char)c;continue;}
                if(n>=10 && printed<kMax) {
                    run[n]=0;
                    IOLog("MEIZU ADRNG %llx: %.92s\n",(unsigned long long)start,run);
                    if(n>92)IOLog("MEIZU ADRNG %llx+: %.92s\n",(unsigned long long)start,run+92);
                    if(n>184)IOLog("MEIZU ADRNG %llx++: %.55s\n",(unsigned long long)start,run+184);
                    if(++printed%5==0)IOSleep(3);
                }
                n=0;
            }
        }
    }
    IOLog("MEIZU ADRNG: done, %u strings printed\n",printed);
    IOFree(buf,16384);meizu21_fw_close(h);
}

/* D329: the rawdump partition now holds the high-pass crash dump of the D328 crash ("Raw_Dmp!"). The kernel's log buffer may be in it: print the strings that belong to the audio
 * test and to the crash, with their byte offsets in the partition, to see how far D328 got. Read only; nothing is written. */
static bool rdFind(const char *hay,const char *needle) {
    for(;*hay;++hay){const char *a=hay,*b=needle;while(*a && *b && *a==*b){++a;++b;}if(!*b)return true;}
    return false;
}
extern "C" void meizu21_rawdump_scan(void) {
    uint64_t blocks=0;
    const int found=meizu21_rawdump_partition(&blocks);
    IOLog("MEIZU RDSCAN: partition %d, %llu blocks\n",found,(unsigned long long)blocks);
    if(!found||!blocks)return;
    enum {kBlocks=32,kMax=260};
    uint8_t *buf=static_cast<uint8_t *>(IOMalloc(kBlocks*4096));
    if(!buf)return;
    if(meizu21_rawdump_read(0,1,buf)) {
        const uint64_t *w=reinterpret_cast<const uint64_t *>(buf);
        IOLog("MEIZU RDSCAN: header words %llx %llx %llx %llx %llx %llx %llx %llx\n",(unsigned long long)w[0],(unsigned long long)w[1],(unsigned long long)w[2],(unsigned long long)w[3],(unsigned long long)w[4],(unsigned long long)w[5],(unsigned long long)w[6],(unsigned long long)w[7]);
    }
    static const char *const pat[]={"meizu gpr d328","smmu audio","meizu gpr: shared","global fault","d328:","panic","unclassified","fault_code","sgfsr","meizu gpr rx op 04","meizu gpr rx op 05"};
    char run[200],low[200];unsigned n=0;uint64_t start=0;
    static uint32_t seen[1024];unsigned ns=0,printed=0,hits=0,runs=0,errors=0;
    for(uint64_t lba=0;lba<blocks;lba+=kBlocks) {
        const uint32_t cnt=blocks-lba<kBlocks?(uint32_t)(blocks-lba):kBlocks;
        if(!meizu21_rawdump_read(lba,cnt,buf)){if(++errors>=5)break;continue;}
        const size_t len=(size_t)cnt*4096;
        for(size_t i=0;i<len;i++) {
            const uint8_t c=buf[i];
            if(c>=0x20 && c<0x7f) {if(!n)start=lba*4096+i;if(n<199)run[n++]=(char)c;continue;}
            if(n>=10) {
                runs++;run[n]=0;
                for(unsigned k=0;k<=n;k++)low[k]=(run[k]>='A'&&run[k]<='Z')?(char)(run[k]+32):run[k];
                bool hit=false;for(unsigned k=0;k<sizeof pat/sizeof pat[0]&&!hit;k++)if(rdFind(low,pat[k]))hit=true;
                if(hit) {
                    hits++;
                    uint32_t hsh=2166136261u;for(unsigned k=0;k<n;k++)hsh=(hsh^(uint8_t)run[k])*16777619u;
                    bool dup=false;for(unsigned k=0;k<ns&&!dup;k++)if(seen[k]==hsh)dup=true;
                    if(!dup && printed<kMax) {
                        if(ns<1024)seen[ns++]=hsh;
                        IOLog("MEIZU RDSCAN %llx: %.92s\n",(unsigned long long)start,run);
                        if(n>92)IOLog("MEIZU RDSCAN %llx+: %.92s\n",(unsigned long long)start,run+92);
                        if(++printed%5==0)IOSleep(3);
                    }
                }
            }
            n=0;
        }
    }
    IOLog("MEIZU RDSCAN: done, %u printable runs, %u hits, %u distinct printed, %u read errors\n",runs,hits,printed,errors);
    IOFree(buf,kBlocks*4096);
}

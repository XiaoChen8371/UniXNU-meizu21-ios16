// SPDX-License-Identifier: BSD-2-Clause-Patent
// Firmware and diagnostic reads begin after normal UFS/GPU coexistence is
// qualified. The live stock layout places modem_a on UFS LUN 4. No write API,
// alternate-slot fallback or fixed personal GPT identifiers are used here.
#include "battery/Meizu21Firmware.h"
#include "battery/Meizu21FirmwareGpt.h"
#include "MeizuAmpCalibration.h"
static Meizu21FirmwarePartition gMeizu21Modem;
static unsigned gMeizu21ModemStage;
static uint32_t gMeizu21ModemResult,gMeizu21ModemSense;
extern "C" void meizu21_modem_status(unsigned *stage,uint32_t *result,uint32_t *sense) {
    // Same worker as the reader, copied into an immutable diagnostic phase.
    *stage=gMeizu21ModemStage;*result=gMeizu21ModemResult;*sense=gMeizu21ModemSense;
}
static IOReturn meizu21FirmwareTransfer(const Meizu21FirmwareReadGrant &grant,uint64_t lba,
                                    uint32_t blocks,void *to) {
    if(blocks>32 || lba>0xffffffffULL || (blocks && (!to || lba>0xffffffffULL-(blocks-1))))
        return kIOReturnBadArgument;
    uint8_t cdb[10]={};
    if(blocks) {
        cdb[0]=0x28;cdb[2]=uint8_t(lba>>24);cdb[3]=uint8_t(lba>>16);
        cdb[4]=uint8_t(lba>>8);cdb[5]=uint8_t(lba);cdb[7]=uint8_t(blocks>>8);cdb[8]=uint8_t(blocks);
    }
    uint32_t scsi=0;IOLockLock(gHost.lock);
    gFirmwareReadGrant=grant;
    IOReturn status=hostScsi((uint8_t)grant.lun,cdb,blocks?10:6,blocks!=0,blocks*4096,1000000,&scsi);
    if(status==kIOReturnSuccess && blocks)memcpy(to,gHost.virt+kDataOffset,blocks*4096);
    if(grant.lun==4){gMeizu21ModemResult=static_cast<uint32_t>(status);gMeizu21ModemSense=gRootDiagnostic.sense;}
    gFirmwareReadGrant={};
    IOLockUnlock(gHost.lock);return status;
}
extern "C" int meizu21_modem_partition(uint64_t *blocks) {
    gMeizu21ModemStage=1;
    if(!blocks || !gHost.ready || gHost.poisoned || !meizu21NativeGpuFsAllowed())return 0;
    if(gMeizu21Modem.blocks){*blocks=gMeizu21Modem.blocks;return 1;}
    bool ready=false;
    gMeizu21ModemStage=2;const Meizu21FirmwareReadGrant metadata={1,0,0,4};
    for(unsigned i=0;i<3 && !ready;i++) {
        ready=meizu21FirmwareTransfer(metadata,0,0,nullptr)==kIOReturnSuccess;
        if(gHost.poisoned)return 0;
        if(!ready)IOSleep(20);
    }
    if(!ready)return 0;
    // These buffers are worker-owned BSS, not a 20 KiB kernel stack frame.
    static uint8_t header[4096],entries[16384],again[4096];
    gMeizu21ModemStage=3;
    if(meizu21FirmwareTransfer(metadata,1,1,header)!=kIOReturnSuccess)return 0;
    gMeizu21ModemStage=4;
    uint32_t bytes=meizu21_fw_gpt_bytes(header,sizeof(header));
    if(!bytes)return 0;
    gMeizu21ModemStage=5;
    if(meizu21FirmwareTransfer(metadata,2,(bytes+4095)/4096,entries)!=kIOReturnSuccess)return 0;
    gMeizu21ModemStage=6;
    Meizu21FirmwarePartition part={};
    if(!meizu21_fw_gpt_partition(header,entries,bytes,&part))return 0;
    gMeizu21ModemStage=7;
    if(meizu21FirmwareTransfer(metadata,1,1,again)!=kIOReturnSuccess || memcmp(header,again,sizeof(header)))return 0;
    gMeizu21Modem=part;*blocks=part.blocks;gMeizu21ModemStage=8;return 1;
}
extern "C" int meizu21_modem_read(uint64_t lba,uint32_t blocks,void *to) {
    if(!gMeizu21Modem.blocks || !to || !blocks || blocks>32 ||
       lba>=gMeizu21Modem.blocks || blocks>gMeizu21Modem.blocks-lba)return 0;
    const Meizu21FirmwareReadGrant grant={2,gMeizu21Modem.first,gMeizu21Modem.blocks,4};
    return meizu21FirmwareTransfer(grant,gMeizu21Modem.first+lba,blocks,to)==kIOReturnSuccess;
}

// Called once by the audio boot worker when the calibration diagnostic is enabled.
static bool meizu21ReadAmpCalibration(MeizuAmpCalibration &out) {
    if (!gHost.ready || gHost.poisoned || !meizu21NativeGpuFsAllowed())
        return false;

    static uint8_t sector[4096], entries[16384];
    const Meizu21FirmwareReadGrant gpt = {3, 0, 0, 0};
    if (meizu21FirmwareTransfer(gpt, 1, 1, sector) != kIOReturnSuccess)
        return false;
    const uint32_t bytes = meizu21_fw_gpt_bytes(sector, sizeof(sector));
    if (!bytes || meizu21FirmwareTransfer(gpt, 2, (bytes + 4095) / 4096, entries) != kIOReturnSuccess)
        return false;

    constexpr unsigned recordOffset = 0x11c00;
    constexpr unsigned recordSector = recordOffset / 4096;
    constexpr unsigned inSector = recordOffset % 4096;
    Meizu21FirmwarePartition part = {};
    if (!meizu21_fw_gpt_partition_named(sector, entries, bytes, "private", &part) ||
        part.blocks <= recordSector)
        return false;

    const uint64_t lba = part.first + recordSector;
    const Meizu21FirmwareReadGrant calibration = {4, lba, 1, 0};
    if (meizu21FirmwareTransfer(calibration, lba, 1, sector) != kIOReturnSuccess)
        return false;
    const bool valid = meizu21ParseAmpCalibration(sector + inSector, sizeof(sector) - inSector, out);
    memset(sector, 0, sizeof(sector));
    return valid;
}

/* D374: the Wi-Fi reference firmware (linux-firmware WCN7850 files: amss, m3, board data) is a 17 MiB FAT16 image carried inside the kernel, so it travels with the boot image.
 * Nothing is read from the rawdump partition any more (the crash dump overwrote it). The two functions keep the names the Wi-Fi code uses; the "partition" is this image. */
__asm__(".section __DATA,__const\n.p2align 12\n.globl _meizu21_wifi_fw_image\n_meizu21_wifi_fw_image:\n"
        ".incbin \"@MEIZU21_ROOT@/native/xnu-meizu21/iokit/Kernel/meizu21-ufs-root/battery/wifi-fw-boot.img\"\n"
        ".globl _meizu21_wifi_fw_image_end\n_meizu21_wifi_fw_image_end:\n.text\n");
extern "C" const uint8_t meizu21_wifi_fw_image[],meizu21_wifi_fw_image_end[];
extern "C" int meizu21_rawdump_partition(uint64_t *blocks) {
    const uint64_t bytes=(uint64_t)(meizu21_wifi_fw_image_end-meizu21_wifi_fw_image);
    if(!blocks || !bytes || (bytes&4095))return 0;
    *blocks=bytes/4096;return 1;
}
extern "C" int meizu21_rawdump_read(uint64_t lba,uint32_t blocks,void *to) {
    const uint64_t total=(uint64_t)(meizu21_wifi_fw_image_end-meizu21_wifi_fw_image)/4096;
    if(!to || !blocks || blocks>32 || lba>=total || blocks>total-lba)return 0;
    memcpy(to,meizu21_wifi_fw_image+lba*4096,(size_t)blocks*4096);return 1;
}

/* D371: the whole GPT of LUN 0, read only, for the dual-boot partition plan. Prints every 4096-byte block as hex lines "MEIZU GPT <P|B> <lba> <offset> <hex>" (128 bytes a line):
 * the primary region is LBA 0..5 (protective MBR, header, 16 KiB entry array), the backup region is the five blocks that end at the backup header's own LBA. Both are read twice
 * and compared. Nothing is written. */
extern "C" int meizu21_gpt_dump(void) {
    if(!gHost.ready || gHost.poisoned || !meizu21NativeGpuFsAllowed()){IOLog("MEIZU GPT: UFS not ready\n");return 0;}
    static uint8_t prim[6*4096],again[6*4096],back[5*4096],back2[5*4096];
    const Meizu21FirmwareReadGrant lead={3,0,0,0};
    if(meizu21FirmwareTransfer(lead,0,6,prim)!=kIOReturnSuccess){IOLog("MEIZU GPT: primary read failed\n");return 0;}
    if(meizu21FirmwareTransfer(lead,0,6,again)!=kIOReturnSuccess || memcmp(prim,again,sizeof prim)){IOLog("MEIZU GPT: primary read not stable\n");return 0;}
    const uint8_t *h=prim+4096;
    if(memcmp(h,"EFI PART",8)){IOLog("MEIZU GPT: no GPT signature at LBA 1\n");return 0;}
    uint64_t alt=0;for(unsigned i=0;i<8;i++)alt|=(uint64_t)h[32+i]<<(8*i);
    uint32_t count=h[80]|(h[81]<<8)|(h[82]<<16)|((uint32_t)h[83]<<24),width=h[84]|(h[85]<<8)|(h[86]<<16)|((uint32_t)h[87]<<24);
    IOLog("MEIZU GPT: primary header ok, backup header LBA %llu (disk %llu blocks of 4096), %u entries of %u bytes\n",(unsigned long long)alt,(unsigned long long)(alt+1),count,width);
    if(alt<8 || alt>0xfffffff0ULL){IOLog("MEIZU GPT: backup LBA out of range\n");return 0;}
    const Meizu21FirmwareReadGrant tail={3,alt-4,5,0};
    if(meizu21FirmwareTransfer(tail,alt-4,5,back)!=kIOReturnSuccess){IOLog("MEIZU GPT: backup read failed\n");return 0;}
    if(meizu21FirmwareTransfer(tail,alt-4,5,back2)!=kIOReturnSuccess || memcmp(back,back2,sizeof back)){IOLog("MEIZU GPT: backup read not stable\n");return 0;}
    static const char hx[]="0123456789abcdef";
    char line[300];
    for(unsigned pass=0;pass<2;pass++){
        const uint8_t *data=pass?back:prim;const unsigned blocks=pass?5:6;const uint64_t lba0=pass?alt-4:0;
        for(unsigned b=0;b<blocks;b++)for(unsigned o=0;o<4096;o+=128){
            const uint8_t *q=data+b*4096+o;bool zero=true;for(unsigned i=0;i<128;i++)if(q[i]){zero=false;break;}
            if(zero)continue;                       // all-zero lines are left out; the host fills them in
            for(unsigned i=0;i<128;i++){line[2*i]=hx[q[i]>>4];line[2*i+1]=hx[q[i]&15];}line[256]=0;
            IOLog("MEIZU GPT %c %llu %u %s\n",pass?'B':'P',(unsigned long long)(lba0+b),o,line);
        }
    }
    IOLog("MEIZU GPT: done\n");
    return 1;
}

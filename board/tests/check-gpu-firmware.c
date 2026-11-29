#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "GpuCodeMemory.h"
#include "Meizu21CpFirmwareImages.h"
int main(void) {
 void *arena=aligned_alloc(4096,HCC_BYTES);
 if(!arena)return 1;
 if(hcc_copy(arena,HCC_BYTES,gMeizu21SqeFirmwareImage,sizeof(gMeizu21SqeFirmwareImage),gMeizu21AqeFirmwareImage,sizeof(gMeizu21AqeFirmwareImage)))return 2;
 if(memcmp((char*)arena+HCC_SQE_OFFSET,gMeizu21SqeFirmwareImage+4,sizeof(gMeizu21SqeFirmwareImage)-4))return 3;
 unsigned char *bad=malloc(sizeof(gMeizu21SqeFirmwareImage));
 if(!bad)return 4;
 memcpy(bad,gMeizu21SqeFirmwareImage,sizeof(gMeizu21SqeFirmwareImage));bad[64]^=1;
 if(!hcc_firmware(bad,sizeof(gMeizu21SqeFirmwareImage),0))return 5;
 free(bad);free(arena);
 puts("PASS: OEM SQE/AQE accepted and exact code arena copied; corrupt SQE rejected. GPU execution not tested.");
 return 0;
}

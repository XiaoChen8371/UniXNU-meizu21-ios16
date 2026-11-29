#include <stdio.h>
#include <string.h>
#include "MeizuGpuQmp.h"
static unsigned kicks;
static void kick(void *cookie){
 volatile uint32_t *r=cookie;++kicks;
 r[10]=0xffff;r[5]=0xffff;r[12]=0xffff;
}
int main(void){
 uint32_t ram[256]={0};ram[0]=0x4d41494c;ram[1]=1;
 ram[7]=104;ram[8]=64;ram[13]=104;ram[14]=192;
 QcomQmp q;qcom_qmp_init(&q,ram,sizeof(ram),kick,ram);
 if(qcom_qmp_step(&q)!=QcomQmpOpen)return 1;
 const char *text="{class: gpu, res: acd, val: 0}";
 if(qcom_qmp_send(&q,text)!=QcomQmpSending || ram[48]!=100)return 2;
 if(memcmp((char*)ram+196,text,strlen(text)+1))return 3;
 if(qcom_qmp_step(&q)!=QcomQmpSending || ram[48]!=100)return 4;
 ram[48]=0;if(qcom_qmp_step(&q)!=QcomQmpOpen)return 5;
 ram[8]=192;unsigned before=kicks;
 qcom_qmp_init(&q,ram,sizeof(ram),kick,ram);
 if(qcom_qmp_step(&q)!=QcomQmpBadDescriptor || kicks!=before)return 6;
 puts("PASS: AOP handshake, ACD payload, pending-send retention, consumption and overlapping mailbox refusal.");
 return 0;
}

/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Meizu SM8650 firmware power acquisition, before ExitBootServices.
 * All votes retained. No GPU firmware, CP, SMMU, or partition operations.
 */
#ifndef MEIZU_GPU_POWER_H
#define MEIZU_GPU_POWER_H
#include "MeizuGpuPowerPolicy.h"
#include "MeizuGpuQmp.h"
#include "MeizuGpuQmp.c"
STATIC EFI_CLOCK_PROTOCOL *mMeizuGpuClock;
STATIC UINTN mMeizuGpuIds[GPP_RESOURCE_COUNT];
STATIC struct gpp_report mMeizuGpuPower;
STATIC QcomQmp mMeizuGpuQmp;
STATIC BOOLEAN mMeizuGpuPowerStarted;
STATIC GPP_U64 MeizuGpuResolve(VOID *Cookie) {
 (VOID)Cookie;
 mMeizuGpuPower.flags|=GPP_PROVIDER_UNBOUNDED;
 EFI_STATUS S=gBS->LocateProtocol(&gEfiClockProtocolGuid,NULL,(VOID**)&mMeizuGpuClock);
 if(EFI_ERROR(S))return S;
 EFI_CLOCK_PROTOCOL *C=mMeizuGpuClock;
 if(!C || !C->GetClockID || !C->EnableClock || !C->SetClockFreqHz || !C->GetClockFreqHz ||
    !C->GetClockPowerDomainID || !C->EnableClockPowerDomain)return EFI_UNSUPPORTED;
 for(unsigned I=0;I<GPP_ACD;I++){
  if(I==GPP_CX)S=C->GetClockPowerDomainID(C,gpp_resource_name(I),&mMeizuGpuIds[I]);
  else S=C->GetClockID(C,gpp_resource_name(I),&mMeizuGpuIds[I]);
  Print(L"MEIZU GPU: resource %a lookup=%r\n",gpp_resource_name(I),S);
  if(EFI_ERROR(S))return S;
 }
 return EFI_SUCCESS;
}
STATIC UINT64 mMeizuGpuIo[8]={13,0,0,0,0,0,0,0};
/* OEM BSP reset addresses: CXO_AON 29610+32 -> 3d99000,
 * CXO 29678+32 -> 3d99104, HUB 29408+32 -> 3d993e4.
 * Deassert only an already asserted reset, after proven CX ownership.
 * Never assert/pulse a reset or touch the GMU CM3 reset here. */
STATIC UINT64 mMeizuGpuResets[8];
STATIC EFI_STATUS MeizuGpuReleaseClockResets(VOID){
 if(!(mMeizuGpuPower.confirmed&(1u<<GPP_CX)))return EFI_NOT_READY;
 CONST UINTN Addresses[]={0x3d99000,0x3d99104,0x3d993e4};
 CONST unsigned Resources[]={GPP_CXO_CLK,GPP_CXO_CLK,GPP_HUB_CLK};
 for(unsigned I=0;I<3;I++){
  volatile UINT32 *Bcr=(volatile UINT32*)Addresses[I];
  UINT32 Before=*Bcr;mMeizuGpuResets[I*2]=Before;
  if(Before==0xffffffffu)return EFI_DEVICE_ERROR;
  if(Before&1u){
   UINTN ClockId=mMeizuGpuIds[Resources[I]];
   EFI_STATUS S;
   if(I==0)S=mMeizuGpuClock->GetClockID(mMeizuGpuClock,"gpu_cc_cxo_aon_clk",&ClockId);
   else S=EFI_SUCCESS;
   if(!EFI_ERROR(S))S=mMeizuGpuClock->ResetClock?
     mMeizuGpuClock->ResetClock(mMeizuGpuClock,ClockId,EFI_CLOCK_RESET_DEASSERT):EFI_UNSUPPORTED;
   mMeizuGpuResets[6]=S;mMeizuGpuResets[7]=Addresses[I];
   if(EFI_ERROR(S))return S;
   __asm__ volatile("dsb sy":::"memory");gBS->Stall(10);
  }
  mMeizuGpuResets[I*2+1]=*Bcr;
  if((*Bcr&1u) || *Bcr==0xffffffffu)return EFI_DEVICE_ERROR;
 }
 return EFI_SUCCESS;
}
STATIC GPP_U64 MeizuGpuInfrastructure(VOID);
STATIC GPP_U64 MeizuGpuResource(VOID *Cookie,unsigned Resource,unsigned Operation,GPP_U32 Rate,GPP_U32 *Actual) {
 (VOID)Cookie;
 if(Resource>=GPP_ACD || !Actual)return EFI_INVALID_PARAMETER;
 EFI_CLOCK_PROTOCOL *C=mMeizuGpuClock;
 if(Operation==GPP_ENABLE){
  if(Resource==GPP_CX)return C->EnableClockPowerDomain(C,mMeizuGpuIds[Resource]);
  if(Resource==GPP_CXO_CLK){GPP_U64 Infra=MeizuGpuInfrastructure();if(Infra)return Infra;}
  EFI_STATUS S=C->EnableClock(C,mMeizuGpuIds[Resource]);
  if(EFI_ERROR(S))return S;
  /* OEM HAL IsOn (ClockDxe RVA f868): CBCR[31:28] is 0 or 2.
   * bit0 is a software enable request, not actual running status. Require
   * the provider's successful IsClockOn too; never convert an error to ON. */
  if(Resource==GPP_CXO_CLK || Resource==GPP_HUB_CLK || Resource==GPP_AHB_CLK ||
     Resource==GPP_SMMU_CLK || Resource==GPP_GMU_CLK){
   BOOLEAN On=FALSE;
   if(!C->IsClockOn)return EFI_UNSUPPORTED;
   S=C->IsClockOn(C,mMeizuGpuIds[Resource],&On);
   if(EFI_ERROR(S))return S;
   if(!On)return EFI_NOT_READY;
  }
  return EFI_SUCCESS;
 }
 if(Operation==GPP_SET_RATE)return C->SetClockFreqHz(C,mMeizuGpuIds[Resource],Rate,EFI_CLOCK_FREQUENCY_HZ_EXACT,Actual);
 if(Operation==GPP_GET_RATE)return C->GetClockFreqHz(C,mMeizuGpuIds[Resource],Actual);
 return EFI_UNSUPPORTED;
}
/* Pineapple GPUCC probe holds CXO_AON and DEMET on before branch setup.
 * Original Meizu BSP descriptors 0x29610/0x296e0 confirm both CBCRs.
 * Called from the first CXO branch acquisition only after the policy has
 * verified CX power on. Never run this from the initial/off CX observation. */
STATIC GPP_U64 MeizuGpuInfrastructure(VOID){
 static BOOLEAN Ready;
 if(Ready)return EFI_SUCCESS;
 EFI_STATUS ResetStatus=MeizuGpuReleaseClockResets();
 if(EFI_ERROR(ResetStatus))return ResetStatus;
 if(!(mMeizuGpuPower.confirmed&(1u<<GPP_CX)))return EFI_NOT_READY;
 CONST UINTN Addresses[]={0x3d9900c,0x3d99004};
 for(unsigned I=0;I<2;I++){
  volatile UINT32 *Cbcr=(volatile UINT32*)Addresses[I];
  UINT32 Before=*Cbcr;
  if(Before==0xffffffffu)return EFI_DEVICE_ERROR;
  UINTN Id;EFI_STATUS S=mMeizuGpuClock->GetClockID(mMeizuGpuClock,
    I==0?"gpu_cc_demet_clk":"gpu_cc_cxo_aon_clk",&Id);
  if(EFI_ERROR(S))return S;
  S=mMeizuGpuClock->EnableClock(mMeizuGpuClock,Id);
  if(EFI_ERROR(S))return S;
  BOOLEAN On=FALSE;
  S=mMeizuGpuClock->IsClockOn?mMeizuGpuClock->IsClockOn(mMeizuGpuClock,Id,&On):EFI_UNSUPPORTED;
  if(EFI_ERROR(S))return S;
  UINT32 State=*Cbcr>>28;
  if(!On || (State!=0 && State!=2))return EFI_NOT_READY;
  Print(L"MEIZU GPU: infrastructure %lx before=%x after=%x\n",Addresses[I],Before,*Cbcr);
 }
 Ready=TRUE;return EFI_SUCCESS;
}
STATIC GPP_U64 MeizuGpuRead(VOID *Cookie,unsigned Reg,GPP_U32 *Value) {
 (VOID)Cookie;
 if(Reg>=GPP_REGISTER_COUNT || !Value)return EFI_INVALID_PARAMETER;
 *Value=*(volatile UINT32*)(UINTN)gpp_register_address(Reg);
 __asm__ volatile("dmb oshld":::"memory");return EFI_SUCCESS;
}
STATIC GPP_U64 MeizuGpuDelay(VOID *Cookie,unsigned Us){(VOID)Cookie;return gBS->Stall(Us);}
STATIC VOID MeizuGpuKick(VOID *Cookie){
 (VOID)Cookie;
 /* Meizu FDT: IPCC at 0x406000, AOP client 0 / signal 0. */
 __asm__ volatile("dsb sy":::"memory");
 *(volatile UINT32*)(UINTN)0x40600c=0;
 __asm__ volatile("dsb sy":::"memory");
}
STATIC GPP_U64 MeizuGpuAcd(VOID *Cookie){
 (VOID)Cookie;
 qcom_qmp_init(&mMeizuGpuQmp,(volatile UINT32*)(UINTN)0xc300000,0x400,MeizuGpuKick,NULL);
 unsigned I;int State=QcomQmpIdle;
 for(I=0;I<1000;I++){
  State=qcom_qmp_step(&mMeizuGpuQmp);
  if(State==QcomQmpOpen)break;
  if(State<0)return EFI_DEVICE_ERROR;
  gBS->Stall(10);
 }
 if(State!=QcomQmpOpen)return EFI_TIMEOUT;
 State=qcom_qmp_send(&mMeizuGpuQmp,"{class: gpu, res: acd, val: 0}");
 if(State!=QcomQmpSending)return EFI_NOT_READY;
 for(I=0;I<1000;I++){
  State=qcom_qmp_step(&mMeizuGpuQmp);
  if(State==QcomQmpOpen)return EFI_SUCCESS;
  if(State<0)return EFI_DEVICE_ERROR;
  gBS->Stall(10);
 }
 /* Preserve an uncertain mailbox; do not clear a message AOP may consume. */
 return EFI_TIMEOUT;
}
STATIC EFI_STATUS PrepareMeizuGpuPower(struct gpp_report *Output){
 if(mMeizuGpuPowerStarted)return EFI_ALREADY_STARTED;
 mMeizuGpuPowerStarted=TRUE;
 gpp_report_init(&mMeizuGpuPower);
 const struct gpp_io Io={NULL,MeizuGpuResolve,MeizuGpuAcd,MeizuGpuResource,MeizuGpuRead,MeizuGpuDelay};
 unsigned Code=meizu_gpp_prepare(&Io,&mMeizuGpuPower);
 CopyMem(Output,&mMeizuGpuPower,sizeof(*Output));
 Print(L"MEIZU GPU: power code=%u phase=%u resource=%u retained=%u ready=%u\n",Code,mMeizuGpuPower.phase,mMeizuGpuPower.resource,mMeizuGpuPower.retained,(mMeizuGpuPower.flags&GPP_READY)!=0);
 if(Code){
  Print(L"MEIZU GPU: detail phase=%u op=%u resource=%u read=%u valid=%x expected=%x observed=%x mask=%x firmware=%lx\n",
   mMeizuGpuPower.failure_phase,mMeizuGpuPower.failure_operation,mMeizuGpuPower.failure_resource,mMeizuGpuPower.last_read,mMeizuGpuPower.valid_reads,mMeizuGpuPower.expected,mMeizuGpuPower.observed,mMeizuGpuPower.mask,mMeizuGpuPower.firmware_status);
  Print(L"MEIZU GPU: retained GMU=%x CX=%x CXHW=%x; no failed prerequisite bypassed\n",mMeizuGpuPower.values[GPP_REG_GMU],mMeizuGpuPower.values[GPP_REG_CX],mMeizuGpuPower.values[GPP_REG_CX_HW]);
 }
 return Code?EFI_DEVICE_ERROR:EFI_SUCCESS;
}
STATIC BOOLEAN MeizuGpuPowerSlot(UINT8 *Tree,UINTN Bytes,UINTN *Offset,UINTN Depth,CONST CHAR8 *Name,UINTN SlotBytes,VOID **Slot){
 if(Depth>64 || *Offset>Bytes || Bytes-*Offset<8)return FALSE;
 UINT32 Props,Children;CopyMem(&Props,Tree+*Offset,4);CopyMem(&Children,Tree+*Offset+4,4);*Offset+=8;
 for(UINT32 I=0;I<Props;I++){
  if(Bytes-*Offset<36)return FALSE;
  UINT32 Len;CopyMem(&Len,Tree+*Offset+32,4);
  BOOLEAN Found=AsciiStrnCmp((CHAR8*)Tree+*Offset,Name,32)==0;
  *Offset+=36;if(Len>Bytes-*Offset)return FALSE;
  if(Found){if(*Slot || Len!=SlotBytes)return FALSE;*Slot=Tree+*Offset;}
  UINTN Pad=ALIGN_VALUE((UINTN)Len,4);if(Pad>Bytes-*Offset)return FALSE;*Offset+=Pad;
 }
 for(UINT32 I=0;I<Children;I++)if(!MeizuGpuPowerSlot(Tree,Bytes,Offset,Depth+1,Name,SlotBytes,Slot))return FALSE;
 return TRUE;
}
STATIC EFI_STATUS BindMeizuGpuPower(VOID *Tree,UINTN Bytes){
 UINTN Offset=0;VOID *Slot=NULL;
 if(!MeizuGpuPowerSlot(Tree,Bytes,&Offset,0,"meizu,gpu-power",sizeof(struct gpp_report),&Slot) || Offset!=Bytes || !Slot)return EFI_COMPROMISED_DATA;
 for(UINTN I=0;I<sizeof(struct gpp_report);I++)if(((UINT8*)Slot)[I])return EFI_COMPROMISED_DATA;
 struct gpp_report Report;
 EFI_STATUS S=PrepareMeizuGpuPower(&Report);
 CopyMem(Slot,&Report,sizeof(Report));
 UINTN IoOffset=0;VOID *IoSlot=NULL;
 if(!MeizuGpuPowerSlot(Tree,Bytes,&IoOffset,0,"meizu,gpu-clock-io",sizeof(mMeizuGpuIo),&IoSlot) || IoOffset!=Bytes || !IoSlot)return EFI_COMPROMISED_DATA;
 CopyMem(IoSlot,mMeizuGpuIo,sizeof(mMeizuGpuIo));
 UINTN ResetOffset=0;VOID *ResetSlot=NULL;
 if(!MeizuGpuPowerSlot(Tree,Bytes,&ResetOffset,0,"meizu,gpu-clock-reset",sizeof(mMeizuGpuResets),&ResetSlot) || ResetOffset!=Bytes || !ResetSlot)return EFI_COMPROMISED_DATA;
 CopyMem(ResetSlot,mMeizuGpuResets,sizeof(mMeizuGpuResets));
 /* A bound failure report disables this optional accelerator in XNU.
  * Keep the existing CPU desktop available when a firmware resource is absent. */
 if(EFI_ERROR(S))Print(L"MEIZU GPU: optional power preparation failed; continuing with GPU disabled\n");
 return EFI_SUCCESS;
}
#endif

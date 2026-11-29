/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Include after GetMap/AllocateWindow. Retains an aligned low CPU page before
 * ExitBootServices. No image bytes, PAS/SMC or target-memory access here.
 */
#ifndef MEIZU_ZAP_RESERVE_H
#define MEIZU_ZAP_RESERVE_H
#include "MeizuZapReport.h"
STATIC BOOLEAN MeizuZapSlot(UINT8 *Tree,UINTN Bytes,UINTN *At,UINTN Depth,VOID **Slot){
 if(Depth>64 || *At>Bytes || Bytes-*At<8)return FALSE;
 UINT32 Props,Children;CopyMem(&Props,Tree+*At,4);CopyMem(&Children,Tree+*At+4,4);*At+=8;
 for(UINT32 I=0;I<Props;I++){
  if(Bytes-*At<36)return FALSE;
  UINT32 Len;CopyMem(&Len,Tree+*At+32,4);
  BOOLEAN Found=AsciiStrnCmp((CHAR8*)Tree+*At,MEIZU_ZAP_PROPERTY,32)==0;
  *At+=36;if(Len>Bytes-*At)return FALSE;
  if(Found){if(*Slot || Len!=MEIZU_ZAP_REPORT_BYTES)return FALSE;*Slot=Tree+*At;}
  UINTN Pad=ALIGN_VALUE((UINTN)Len,4);if(Pad>Bytes-*At)return FALSE;*At+=Pad;
 }
 for(UINT32 I=0;I<Children;I++)if(!MeizuZapSlot(Tree,Bytes,At,Depth+1,Slot))return FALSE;
 return TRUE;
}
STATIC EFI_STATUS BindMeizuZapReservation(VOID *Tree,UINTN TreeBytes,UINT64 Kernel,UINT64 KernelBytes){
 VOID *Slot=NULL;UINTN At=0;
 if(!MeizuZapSlot(Tree,TreeBytes,&At,0,&Slot) || At!=TreeBytes || !Slot)return EFI_COMPROMISED_DATA;
 struct MeizuZapReport R;ZeroMem(&R,sizeof(R));R.magic=0x31525a4d;R.version=1;R.bytes=sizeof(R);
 R.target_page=0x9b098000;R.target_gpu=0x9b09a000;R.target_bytes=8192;R.kernel_base=Kernel;R.kernel_bytes=KernelBytes;
 EFI_PHYSICAL_ADDRESS Raw=0xffffffffULL;
 EFI_STATUS S=gBS->AllocatePages(AllocateMaxAddress,EfiLoaderData,7,&Raw);
 if(!EFI_ERROR(S)){
  R.raw_base=Raw;R.raw_bytes=7*4096;R.metadata=ALIGN_VALUE(Raw,SIZE_16KB);
  EFI_MEMORY_DESCRIPTOR *Map=NULL;UINTN Capacity=0,Size=0,Key=0,Stride=0;unsigned Coverage=0;
  S=GetMap(&Map,&Capacity,&Size,&Key,&Stride);
  if(!EFI_ERROR(S)){
   for(UINTN Offset=0;Offset+Stride<=Size;Offset+=Stride){
    EFI_MEMORY_DESCRIPTOR *D=(EFI_MEMORY_DESCRIPTOR*)((UINT8*)Map+Offset);
    if(D->Type!=EfiReservedMemoryType)continue;
    UINT64 End=D->PhysicalStart+EFI_PAGES_TO_SIZE(D->NumberOfPages);
    for(unsigned I=0;I<4;I++)if(D->PhysicalStart<=R.target_page+I*4096 && End>=R.target_page+(I+1)*4096)Coverage|=1u<<I;
   }
   if(Coverage!=15)S=EFI_ACCESS_DENIED;
  }
  if(Map)FreePool(Map);
  if(!EFI_ERROR(S)){
   R.flags=MEIZU_ZAP_READY;R.crc=meizuZapReportCrc(&R);
   if(!meizuZapReportValid(&R)){R.flags=0;S=EFI_COMPROMISED_DATA;}
   else {ZeroMem((VOID*)(UINTN)R.metadata,SIZE_16KB);WriteBackInvalidateDataCacheRange((VOID*)(UINTN)R.metadata,SIZE_16KB);}
  }
 }
 R.status=EFI_ERROR(S)?1u:0u;R.crc=meizuZapReportCrc(&R);CopyMem(Slot,&R,sizeof(R));
 Print(L"MEIZU ZAP: reservation=%r metadata=%lx target=%lx; no authentication attempted\n",S,R.metadata,R.target_gpu);
 /* Even a failed optional reservation is a valid scalar report. Never free
  * any acquired raw page, and let the CPU desktop continue without GPU. */
 return EFI_SUCCESS;
}
#endif

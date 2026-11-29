/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Optional additional-bank reservation. Include after GetMap/AllocateWindow.
 * Only EfiConventionalMemory is acquired; device/firmware carveouts are excluded.
 * Kernel dense-page and extra-physmap support must be enabled before using it.
 */
#ifndef MEIZU_RAM_RESERVE_H
#define MEIZU_RAM_RESERVE_H
#include "MeizuRamRanges.h"
STATIC BOOLEAN MeizuRamSlot(UINT8 *Tree,UINTN Bytes,UINTN *At,UINTN Depth,VOID **Slot){
 if(Depth>64 || *At>Bytes || Bytes-*At<8)return FALSE;
 UINT32 Props,Children;CopyMem(&Props,Tree+*At,4);CopyMem(&Children,Tree+*At+4,4);*At+=8;
 for(UINT32 I=0;I<Props;I++){
  if(Bytes-*At<36)return FALSE;
  UINT32 Len;CopyMem(&Len,Tree+*At+32,4);BOOLEAN Found=AsciiStrnCmp((CHAR8*)Tree+*At,MEIZU_RAM_PROPERTY,32)==0;
  *At+=36;if(Len>Bytes-*At)return FALSE;
  if(Found){if(*Slot || Len!=sizeof(struct MeizuRamRanges))return FALSE;*Slot=Tree+*At;}
  UINTN Pad=ALIGN_VALUE((UINTN)Len,4);if(Pad>Bytes-*At)return FALSE;*At+=Pad;
 }
 for(UINT32 I=0;I<Children;I++)if(!MeizuRamSlot(Tree,Bytes,At,Depth+1,Slot))return FALSE;
 return TRUE;
}
STATIC BOOLEAN gMeizuRamBs=FALSE;
STATIC BOOLEAN gMeizuRamHi=FALSE;
STATIC BOOLEAN MeizuNamedSlot(UINT8 *Tree,UINTN Bytes,UINTN *At,UINTN Depth,VOID **Slot,CONST CHAR8 *Name,UINT32 Want){
 if(Depth>64 || *At>Bytes || Bytes-*At<8)return FALSE;
 UINT32 Props,Children;CopyMem(&Props,Tree+*At,4);CopyMem(&Children,Tree+*At+4,4);*At+=8;
 for(UINT32 I=0;I<Props;I++){
  if(Bytes-*At<36)return FALSE;
  UINT32 Len;CopyMem(&Len,Tree+*At+32,4);BOOLEAN Found=AsciiStrnCmp((CHAR8*)Tree+*At,Name,32)==0;
  *At+=36;if(Len>Bytes-*At)return FALSE;
  if(Found){if(*Slot || Len!=Want)return FALSE;*Slot=Tree+*At;}
  UINTN Pad=ALIGN_VALUE((UINTN)Len,4);if(Pad>Bytes-*At)return FALSE;*At+=Pad;
 }
 for(UINT32 I=0;I<Children;I++)if(!MeizuNamedSlot(Tree,Bytes,At,Depth+1,Slot,Name,Want))return FALSE;
 return TRUE;
}
#define MEIZU_MEMMAP_BYTES 8192u
STATIC VOID MeizuDumpMemMap(VOID *Tree,UINTN TreeBytes,EFI_MEMORY_DESCRIPTOR *Map,UINTN Size,UINTN Stride){
 VOID *Slot=NULL;UINTN At=0;
 if(!MeizuNamedSlot(Tree,TreeBytes,&At,0,&Slot,"meizu,efi-memmap",MEIZU_MEMMAP_BYTES) || !Slot)return;
 UINT8 *P=Slot;UINT32 Count=0,Seen=0;UINT32 Max=(MEIZU_MEMMAP_BYTES-16)/24;
 UINT32 Type=0,Attr=0;UINT64 Start=0,Pages=0;BOOLEAN Open=FALSE;
 for(UINTN Offset=0;Offset+Stride<=Size;Offset+=Stride){
  EFI_MEMORY_DESCRIPTOR *D=(EFI_MEMORY_DESCRIPTOR*)((UINT8*)Map+Offset);Seen++;
  if(Open && D->Type==Type && D->PhysicalStart==Start+Pages*EFI_PAGE_SIZE){Pages+=D->NumberOfPages;continue;}
  if(Open && Count<Max){UINT8 *E=P+16+Count*24;CopyMem(E,&Type,4);CopyMem(E+4,&Attr,4);CopyMem(E+8,&Start,8);CopyMem(E+16,&Pages,8);Count++;}
  Open=TRUE;Type=D->Type;Attr=(UINT32)D->Attribute;Start=D->PhysicalStart;Pages=D->NumberOfPages;
 }
 if(Open && Count<Max){UINT8 *E=P+16+Count*24;CopyMem(E,&Type,4);CopyMem(E+4,&Attr,4);CopyMem(E+8,&Start,8);CopyMem(E+16,&Pages,8);Count++;}
 UINT32 Magic=0x50414d4d;CopyMem(P,&Magic,4);CopyMem(P+4,&Count,4);CopyMem(P+8,&Seen,4);
}
/* D230: this phone's own device tree (backups/pre-ios-20261108/running-fdt.dts, "memory" node + ddr-regions: 2 GiB @0x80000000, 4 GiB @0x880000000, 6 GiB @0x980000000 = 12 GiB)
 * lists RAM that the static UEFI memory map never advertises. These are the usable pieces of it; every range is clipped against every UEFI descriptor before it is added. */
STATIC CONST UINT64 gMeizuHiRam[][2]={
 {0x8c0000000ULL,0x980000000ULL},   /* 3 GiB right below the kernel window */
 {0x880000000ULL,0x8af900000ULL},   /* 761 MiB */
 {0x8b0000000ULL,0x8ba300000ULL},   /* 163 MiB */
 {0xa1f80000ULL,0xd4e00000ULL},     /* low DRAM around the UEFI image; the part UEFI describes is clipped away */
};
STATIC VOID MeizuAddBank(struct MeizuRamRanges *Report,UINT64 Start,UINT64 End){
 Start=ALIGN_VALUE(Start,MEIZU_RAM_PAGE);End&=~((UINT64)MEIZU_RAM_PAGE-1);
 if(End<=Start || End-Start<0x100000ULL || Report->count>=MEIZU_RAM_BANKS)return;
 UINT64 Bytes=End-Start;if(Bytes>0x400000000ULL-Report->total)return;
 for(UINT32 I=0;I<Report->count;I++)if(Start<Report->bank[I].base+Report->bank[I].bytes && Report->bank[I].base<End)return;
 struct MeizuRamBank *B=&Report->bank[Report->count++];B->base=Start;B->bytes=Bytes;B->first_page=Report->total/MEIZU_RAM_PAGE;Report->total+=Bytes;
}
STATIC VOID MeizuClipAdd(struct MeizuRamRanges *Report,EFI_MEMORY_DESCRIPTOR *Map,UINTN Size,UINTN Stride,UINT64 Start,UINT64 End){
 for(UINT32 Guard=0;Guard<512 && Start<End;Guard++){
  UINT64 Best=MAX_UINT64,BestEnd=0;
  for(UINTN Offset=0;Offset+Stride<=Size;Offset+=Stride){
   EFI_MEMORY_DESCRIPTOR *D=(EFI_MEMORY_DESCRIPTOR*)((UINT8*)Map+Offset);
   UINT64 Ds=D->PhysicalStart,De=Ds+EFI_PAGES_TO_SIZE(D->NumberOfPages);
   if(De<=Start || Ds>=End)continue;
   if(Ds<Best){Best=Ds;BestEnd=De;}
  }
  if(Best==MAX_UINT64){MeizuAddBank(Report,Start,End);return;}
  if(Best>Start)MeizuAddBank(Report,Start,Best);
  if(BestEnd>Start)Start=BestEnd;else return;
 }
}
STATIC EFI_STATUS BindMeizuRamOwnership(VOID *Tree,UINTN TreeBytes,UINT64 Kernel,UINT64 KernelBytes,UINT64 *Actual){
 VOID *Slot=NULL;UINTN At=0;
 if(!Actual || !MeizuRamSlot(Tree,TreeBytes,&At,0,&Slot) || At!=TreeBytes || !Slot)return EFI_COMPROMISED_DATA;
 struct MeizuRamRanges Report;ZeroMem(&Report,sizeof(Report));
 Report.magic=0x314d524d;Report.version=1;Report.bytes=sizeof(Report);Report.count=1;
 Report.kernel_base=Kernel;Report.kernel_bytes=KernelBytes;Report.total=KernelBytes;
 Report.bank[0].base=Kernel;Report.bank[0].bytes=KernelBytes;
 EFI_MEMORY_DESCRIPTOR *Map=NULL;UINTN Capacity=0,Size=0,Key=0,Stride=0;
 EFI_STATUS Status=GetMap(&Map,&Capacity,&Size,&Key,&Stride);
 if(EFI_ERROR(Status)){if(Map)FreePool(Map);return Status;}
 MeizuDumpMemMap(Tree,TreeBytes,Map,Size,Stride);
 UINT64 FirmwareHeap=64*1024*1024;
 for(UINTN Offset=0;Offset+Stride<=Size && Report.count<MEIZU_RAM_BANKS;Offset+=Stride){
  EFI_MEMORY_DESCRIPTOR *D=(EFI_MEMORY_DESCRIPTOR*)((UINT8*)Map+Offset);
  BOOLEAN Bs=((D->Type==EfiBootServicesCode || D->Type==EfiBootServicesData) && (D->Attribute&EFI_MEMORY_WB));
  if((D->Type!=EfiConventionalMemory && !(Bs && gMeizuRamBs)) || !D->NumberOfPages || D->NumberOfPages>(MAX_UINT64-D->PhysicalStart)/EFI_PAGE_SIZE)continue;
  UINT64 Start=ALIGN_VALUE(D->PhysicalStart,MEIZU_RAM_PAGE);
  UINT64 End=(D->PhysicalStart+EFI_PAGES_TO_SIZE(D->NumberOfPages))&~((UINT64)MEIZU_RAM_PAGE-1);
  if(Start<0x40000000ULL || End<=Start || End>0xb00000000ULL)continue;
  UINT64 Bytes=End-Start;
  // Leave a finite firmware heap for final console, touch handoff and memory-map calls.
  if(Bs){if(Bytes<0x200000ULL)continue;}else
  if(FirmwareHeap){UINT64 Keep=MIN(Bytes,FirmwareHeap);Start+=Keep;Bytes-=Keep;FirmwareHeap-=Keep;}
  if(!Bytes || Bytes>0x400000000ULL-Report.total)continue;
  EFI_PHYSICAL_ADDRESS Address=Start;
  // Boot-services memory is free once ExitBootServices returns; DarwinBoot copies everything it hands over into the kernel window.
  if(!Bs){Status=gBS->AllocatePages(AllocateAddress,EfiLoaderData,EFI_SIZE_TO_PAGES(Bytes),&Address);
  if(EFI_ERROR(Status))continue;}
  struct MeizuRamBank *B=&Report.bank[Report.count++];B->base=Address;B->bytes=Bytes;B->first_page=Report.total/MEIZU_RAM_PAGE;Report.total+=Bytes;
 }
 if(gMeizuRamHi)for(UINTN I=0;I<sizeof(gMeizuHiRam)/sizeof(gMeizuHiRam[0]);I++)MeizuClipAdd(&Report,Map,Size,Stride,gMeizuHiRam[I][0],gMeizuHiRam[I][1]);
 FreePool(Map);Report.crc=meizuRamCrc(&Report);
 if(!meizuRamValid(&Report))return EFI_COMPROMISED_DATA;
 CopyMem(Slot,&Report,sizeof(Report));*Actual=Report.total;
 Print(L"MEIZU RAM: owned banks=%u total=%lu primary=%lu; firmware carveouts excluded\n",Report.count,Report.total,KernelBytes);
 return EFI_SUCCESS;
}
#endif

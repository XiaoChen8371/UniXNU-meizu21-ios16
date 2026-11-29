// SPDX-License-Identifier: BSD-2-Clause-Patent
// A native DarwinBoot integration runner. Reads files from its own EFI volume.
#include <Uefi.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DevicePathLib.h>
#include <Protocol/LoadedImage.h>
#include <Protocol/SimpleFileSystem.h>
#include <Protocol/UniXNULoader.h>
EFI_STATUS EFIAPI NativeSmokeEntry(EFI_HANDLE Image,EFI_SYSTEM_TABLE *SystemTable) {
 (VOID)SystemTable;
 EFI_LOADED_IMAGE_PROTOCOL *Loaded=NULL;EFI_HANDLE Driver=NULL;
 EFI_SIMPLE_FILE_SYSTEM_PROTOCOL *Fs=NULL;EFI_FILE_PROTOCOL *Root=NULL,*File=NULL;
 UNIXNU_LOADER_PROTOCOL *Loader=NULL;UNIXNU_LOADER_BOOT_REQUEST Request;
 EFI_STATUS Status=gBS->HandleProtocol(Image,&gEfiLoadedImageProtocolGuid,(VOID**)&Loaded);
 if(EFI_ERROR(Status))return Status;
 EFI_DEVICE_PATH_PROTOCOL *Path=FileDevicePath(Loaded->DeviceHandle,L"\\DarwinBoot.efi");
 Status=gBS->LoadImage(FALSE,Image,Path,NULL,0,&Driver);FreePool(Path);
 if(EFI_ERROR(Status)){Print(L"NATIVE: loader LoadImage=%r\n",Status);return Status;}
 Status=gBS->StartImage(Driver,NULL,NULL);if(EFI_ERROR(Status))return Status;
 Status=gBS->LocateProtocol(&gUniXNULoaderProtocolGuid,NULL,(VOID**)&Loader);if(EFI_ERROR(Status))return Status;
 Status=gBS->HandleProtocol(Loaded->DeviceHandle,&gEfiSimpleFileSystemProtocolGuid,(VOID**)&Fs);if(EFI_ERROR(Status))return Status;
 Status=Fs->OpenVolume(Fs,&Root);if(EFI_ERROR(Status))return Status;
 Status=Root->Open(Root,&File,L"\\root.hfsx",EFI_FILE_MODE_READ,0);if(EFI_ERROR(Status)){Root->Close(Root);return Status;}
 EFI_FILE_PROTOCOL *Marker=NULL;
 BOOLEAN Desktop=!EFI_ERROR(Root->Open(Root,&Marker,L"\\desktop.full",EFI_FILE_MODE_READ,0));
 if(Marker)Marker->Close(Marker);
 UINTN Size=Desktop?2490191872ULL+67108864:64*1024*1024;VOID *Ramdisk=AllocatePool(Size);
 if(!Ramdisk){File->Close(File);Root->Close(Root);return EFI_OUT_OF_RESOURCES;}
 Status=File->Read(File,&Size,Ramdisk);File->Close(File);
 if(Desktop && !EFI_ERROR(Status)){
  CHAR16 *Parts[2]={L"\\root.01",L"\\root.02"};
  for(UINTN Part=0;Part<2;Part++){
   Status=Root->Open(Root,&File,Parts[Part],EFI_FILE_MODE_READ,0);if(EFI_ERROR(Status))break;
   UINTN Bytes=2490191872ULL+67108864-Size;
   Status=File->Read(File,&Bytes,(UINT8*)Ramdisk+Size);File->Close(File);Size+=Bytes;
   if(EFI_ERROR(Status))break;
  }
 }
 Root->Close(Root);
 if(EFI_ERROR(Status))return Status;
 ZeroMem(&Request,sizeof(Request));Request.Volume=Loaded->DeviceHandle;
 Request.KernelPath=L"\\kernel.macho";
 Request.BootArgs=L"cpus=1 -v debug=0x100 rd=md0 rootrw=1 serial=0 meizu_goodix=0 meizu21_bl=0 sweetfb_hz=60";
 if(Desktop)Request.BootArgs=L"cpus=1 -v debug=0x100 rd=md0 rootrw=0 serial=0 meizu_goodix=0 meizu21_bl=0 sweetfb_hz=60 meizu_native_apfs=1 meizu_qemu_roots=1 sweetsample=chronod,PosterBoard,lsd,xpcproxy meizu_qemu_boot_bytes=67108864 meizu_qemu_system_bytes=2490191872 sweethidtest=120 meizu_memory_probe=1 sweetfb_noconsole=1 msgbuf=1048576 interrupt-masked-debug-mode=0 slto_us=5000000 unentitled_ios_sim_launch=1 meizu_ui_compat=1 meizu21_epoch=1794377966";
 Request.Ramdisk=Ramdisk;Request.RamdiskSize=Size;
 Print(L"NATIVE: DarwinBoot + Darwin22 + HFSX ramdisk; no disk writes\n");
 Status=Loader->Boot(Loader,&Request);Print(L"NATIVE: boot returned %r\n",Status);return Status;
}

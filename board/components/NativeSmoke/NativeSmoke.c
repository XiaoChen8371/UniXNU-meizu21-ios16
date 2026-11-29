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
 UINTN Size=64*1024*1024;VOID *Ramdisk=AllocatePool(Size);
 if(!Ramdisk){File->Close(File);Root->Close(Root);return EFI_OUT_OF_RESOURCES;}
 Status=File->Read(File,&Size,Ramdisk);File->Close(File);Root->Close(Root);
 if(EFI_ERROR(Status))return Status;
 ZeroMem(&Request,sizeof(Request));Request.Volume=Loaded->DeviceHandle;
 Request.KernelPath=L"\\kernel.macho";
 Request.BootArgs=L"cpus=1 -v debug=0x100 rd=md0 rootrw=1 serial=0 meizu_goodix=0 sweetfb_hz=60";
 Request.Ramdisk=Ramdisk;Request.RamdiskSize=Size;
 Print(L"NATIVE: DarwinBoot + Darwin22 + HFSX ramdisk; no disk writes\n");
 Status=Loader->Boot(Loader,&Request);Print(L"NATIVE: boot returned %r\n",Status);return Status;
}

/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Board bootstrap -> native DarwinBoot protocol. The only reused prelude is
 * the physically qualified stock Meizu UEFI/clock/UFS initialization.
 * No legacy XNU entry, return hook, shared I/O mailbox or userdata writes.
 */
struct mz_native_file {efi_file protocol;const uint8_t *data;uint64_t bytes,position;};
static struct mz_native_file mzFiles[3];
static const char *mzNames[3]={"kernel.macho","kernel.macho.adt","root"};
static int mzName(const char16 *wide,const char *ascii){
 if(*wide=='\\')wide++;
 for(;*ascii;ascii++,wide++)if(*wide!=(uint8_t)*ascii)return 0;
 return *wide==0;
}
static efi_status mzClose(efi_file *file){(void)file;return 0;}
static efi_status mzRead(efi_file *file,uint64_t *bytes,void *out){
 struct mz_native_file *f=(struct mz_native_file*)file;
 if(*bytes>f->bytes-f->position)*bytes=f->bytes-f->position;
 memcpy(out,f->data+f->position,*bytes);f->position+=*bytes;return 0;
}
static efi_status mzInfo(efi_file *file,const efi_guid *type,uint64_t *bytes,void *out){
 static const efi_guid info=EFI_FILE_INFO_GUID;
 if(memcmp(type,&info,sizeof(info)))return EFI_ERROR_BIT|3;
 if(*bytes<96){*bytes=96;return EFI_BUFFER_TOO_SMALL;}
 memset(out,0,96);uint64_t *data=out;data[0]=96;data[1]=((struct mz_native_file*)file)->bytes;data[2]=data[1];*bytes=96;return 0;
}
static efi_status mzOpen(efi_file *root,efi_file **file,const char16 *name,uint64_t mode,uint64_t attributes){
 (void)root;(void)attributes;if(mode!=EFI_FILE_MODE_READ)return EFI_ERROR_BIT|8;
 for(unsigned i=0;i<2;i++)if(mzName(name,mzNames[i])){mzFiles[i].position=0;*file=&mzFiles[i].protocol;return 0;}
 return EFI_ERROR_BIT|14;
}
static efi_status mzVolume(efi_simple_fs *fs,efi_file **root){(void)fs;*root=&mzFiles[2].protocol;return 0;}
static const uint8_t *mzPayload(const char *name,uint32_t *size){
 const struct payload_header *h=(const void*)PAYLOAD_BASE;
 const uint8_t *p=(const void*)(h+1),*end=p+payload_walk_size(h->size);
 while(p+sizeof(struct payload_entry)<=end){
  const struct payload_entry *e=(const void*)p;
  if(!e->name[0] || e->size>(uint64_t)(end-p-sizeof(*e)))break;
  if(str_eq(e->name,name)){*size=e->size;return p+sizeof(*e);}
  p+=sizeof(*e)+((e->size+15u)&~15u);
 }
 *size=0;return NULL;
}
struct mz_boot_request {
 efi_handle volume;const char16 *kernel_path,*boot_args;void *device_tree;uint64_t device_tree_size;
 void *ramdisk;uint64_t ramdisk_size;const void *kexts;uint64_t kext_count;
};
struct mz_loader {uint32_t revision;efi_status (*boot)(struct mz_loader*,const struct mz_boot_request*);};
static void meizu_native_boot(void){
 static const efi_guid fs_guid=EFI_SIMPLE_FILE_SYSTEM_GUID;
 static const efi_guid loader_guid={0x0f0a492e,0x5a6a,0x49f6,{0xa1,0xbf,0x74,0x3c,0x87,0xab,0x1c,0xfe}};
 static efi_simple_fs fs={0x10000,mzVolume};
 uint32_t kernel_bytes=0,adt_bytes=0,driver_bytes=0,root_bytes=0,args_bytes=0;
 const uint8_t *kernel=mzPayload("kernel",&kernel_bytes),*adt=mzPayload("native.adt",&adt_bytes);
 const uint8_t *driver=mzPayload("native.loader",&driver_bytes),*root=mzPayload("ramdisk",&root_bytes);
 const uint8_t *args=mzPayload("cmdline",&args_bytes);
 if(!kernel || !adt || !driver || !root || !args || args_bytes>608){print("NATIVE: incomplete payload\n");return;}
 for(unsigned i=0;i<3;i++)mzFiles[i].protocol=(efi_file){.revision=0x10000,.open=mzOpen,.close=mzClose,.read=mzRead,.get_info=mzInfo};
 mzFiles[0].data=kernel;mzFiles[0].bytes=kernel_bytes;
 mzFiles[1].data=adt;mzFiles[1].bytes=adt_bytes;
 efi_handle volume=NULL,loaded=NULL;
 typedef efi_status (*Install)(efi_handle*,const efi_guid*,uint32_t,void*);
 efi_status status=((Install)BS->install_protocol_interface)(&volume,&fs_guid,0,&fs);
 if(EFI_ERROR(status)){print("NATIVE: memory volume=%x\n",status);return;}
 status=BS->load_image(0,IMAGE,NULL,(void*)driver,driver_bytes,&loaded);
 if(!EFI_ERROR(status))status=BS->start_image(loaded,NULL,NULL);
 if(EFI_ERROR(status)){print("NATIVE: DarwinBoot load/start=%x\n",status);return;}
 struct mz_loader *loader=NULL;status=BS->locate_protocol(&loader_guid,NULL,(void**)&loader);
 if(EFI_ERROR(status) || loader->revision!=0x20000){print("NATIVE: loader protocol=%x\n",status);return;}
 static char16 command[608];for(unsigned i=0;i<args_bytes;i++)command[i]=args[i];
 static const char16 path[]={'\\','k','e','r','n','e','l','.','m','a','c','h','o',0};
 struct mz_boot_request request={.volume=volume,.kernel_path=path,.boot_args=command,.ramdisk=(void*)root,.ramdisk_size=root_bytes};
#if defined(MEIZU21_HARDWARE_DIAG)
 print("MEIZU HARDWARE DIAG: kernel + GPU + keys; no iOS system root\n");
#elif defined(MEIZU21_NATIVE_APFS_ROOT)
 print("NATIVE v22: DarwinBoot/Darwin22; native UFS APFS root + md1 bootstrap\n");
#elif defined(MEIZU21_NATIVE_UFS_ROOT)
 request.ramdisk=NULL;request.ramdisk_size=0;
 print("NATIVE v21: DarwinBoot/Darwin22; native UFS HFSX root; Goodix HID\n");
#else
 print("NATIVE v20: actual DarwinBoot/Darwin22/HFSX handoff; userdata untouched\n");
#endif
 status=loader->boot(loader,&request);print("NATIVE: DarwinBoot returned %x\n",status);
}

/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Included after symlinkat_internal, so native boot preparation uses the
 * normal VFS authorization, ownership, labeling and cleanup path.
 */
#if defined(ARM64_BOARD_CONFIG_SWEET)
void meizu_prepare_cache_paths(void)
{
 int native_root=0;
 PE_parse_boot_argn("meizu21_native_root",&native_root,sizeof(native_root));
 if(native_root!=1)return;
 int apfs_root=0;PE_parse_boot_argn("meizu_native_apfs",&apfs_root,sizeof(apfs_root));
 if(apfs_root==1)return;
 const char *source="/System/Cryptexes/OS/System/Library/Caches/com.apple.dyld/dyld_shared_cache_arm64";
 vnode_t cache=NULLVP;
 int error=vnode_lookup(source,0,&cache,vfs_context_kernel());
 if(error){printf("MEIZU CACHE: installed cache missing, errno=%d\n",error);return;}
 vnode_put(cache);
 static const struct {const char *link,*target;} paths[]={
  {"/System/Library/Caches","/System/Cryptexes/OS/System/Library/Caches"},
  {"/System/Library/Caches/com.apple.dyld","/System/Cryptexes/OS/System/Library/Caches/com.apple.dyld"},
  {"/System/Library/dyld","/System/Cryptexes/OS/System/Library/Caches/com.apple.dyld"}
 };
 for(unsigned i=0;i<sizeof(paths)/sizeof(paths[0]);i++){
  vnode_t existing=NULLVP;
  error=vnode_lookup(paths[i].link,VNODE_LOOKUP_NOFOLLOW,&existing,vfs_context_kernel());
  if(!error){vnode_put(existing);continue;}
  if(error!=ENOENT){printf("MEIZU CACHE: lookup %s errno=%d\n",paths[i].link,error);continue;}
  error=symlinkat_internal(vfs_context_kernel(),(user_addr_t)paths[i].target,
      AT_FDCWD,(user_addr_t)paths[i].link,UIO_SYSSPACE);
  printf("MEIZU CACHE: link %s errno=%d\n",paths[i].link,error);
 }
 cache=NULLVP;
 error=vnode_lookup("/System/Library/Caches/com.apple.dyld/dyld_shared_cache_arm64",0,&cache,vfs_context_kernel());
 if(!error)vnode_put(cache);
 printf("MEIZU CACHE: standard cache lookup errno=%d\n",error);
}
#endif

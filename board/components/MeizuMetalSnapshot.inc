/* SPDX-License-Identifier: MIT
 * Cached-only GPU publication and Metal refusal snapshot; no GPU register access.
 */
extern "C" volatile uint64_t native_adreno_wc_lazy[2];
extern "C" volatile uint32_t native_adreno_fence_wait[8],native_adreno_wc_audit[6],native_adreno_coherent_skips[4],native_adreno_io_coherent,native_adreno_wc_distrusted,native_adreno_coherent_import_fallbacks;
extern "C" volatile uint64_t native_adreno_submit_batches[4];
extern "C" volatile uint64_t native_adreno_reassert_pages;
extern "C" volatile uint64_t native_adreno_vm_stat[8];
extern "C" volatile uint64_t native_adreno_lock_stat[5],native_adreno_poll_fast,native_adreno_lock_where,native_adreno_lock_method[20][3],native_adreno_submit_phase[5],meizu21_normalize_stat[2],native_adreno_bo_phase[2][4],native_adreno_close_pieces;
extern "C" unsigned meizu21_cpu_freq_probe(char*,unsigned);
extern "C" unsigned meizu21_gpu_freq_row(char*,unsigned);
extern "C" unsigned meizu21_coherence_row(char*,unsigned);
extern "C" unsigned meizu21_prep_row(char*,unsigned);
extern "C" unsigned meizu21_display_row(char*,unsigned);
extern "C" unsigned meizu21_wifi_row(char*,unsigned);
extern "C" unsigned meizu21_usb_row(char*,unsigned);
extern "C" unsigned meizu21_haptic_row(char*,unsigned);
extern "C" unsigned meizu21_touch_row(char*,unsigned);
extern "C" volatile int32_t native_adsp_stats[16],meizu21_battery_stats[16],meizu21_battery_est[8];
extern "C" unsigned meizu_metal_snapshot(char *out,unsigned capacity,unsigned page){
 if(!out || !capacity)return 0;unsigned used=0;out[0]=0;
 auto add=[&](const char*fmt,auto...args){if(used>=capacity-1)return;int n=snprintf(out+used,capacity-used,fmt,args...);if(n>0)used+=(unsigned)n<capacity-used?(unsigned)n:capacity-used-1;};
 char build[32]="native";PE_parse_boot_argn("meizu_build",build,sizeof(build));build[31]=0;
 if(page==2){
  /* Page 3: where the compositor's render thread spends its time (the plugin samples it every 10 ms and counts). */
  add("MEIZU GPU PROFILE %s (page 3 of 4)\n",build);
  {uint64_t abs=0,ns=0;clock_get_uptime(&abs);absolutetime_to_nanoseconds(abs,&ns);add("UP %llus\n",(unsigned long long)(ns/1000000000ull));}
  {char freq[320];meizu21_cpu_freq_probe(freq,sizeof freq);add("%s",freq);}
  {char g[160];meizu21_gpu_freq_row(g,sizeof g);add("%s",g);}
  {char c[300];meizu21_touch_row(c,sizeof c);add("%s",c);}
  {char c[400];meizu21_wifi_row(c,sizeof c);add("%s",c);}
  {char c[260];meizu21_usb_row(c,sizeof c);add("%s",c);}
  {char c[200];meizu21_haptic_row(c,sizeof c);add("%s",c);}
  {char c[2600];meizu21_display_row(c,sizeof c);add("%s",c);}
  {const volatile int32_t *a=native_adsp_stats,*b=meizu21_battery_stats;
   add("ADSP st=%d err=%d fw=%dKiB up=%dms rx/tx=%d/%d\n",(int)a[0],(int)a[1],(int)a[7],(int)a[8],(int)a[9],(int)a[10]);
   add("BAT st=%d cap=%d.%02d%% status=%d usb=%d valid=%x resp=%d err=%d tmo=%d\n",(int)b[0],(int)(b[1]/100),(int)(b[1]<0?0:b[1]%100),(int)b[2],(int)b[3],
    (unsigned)b[4],(int)b[5],(int)b[6],(int)b[7]);
   {const volatile int32_t *e=meizu21_battery_est;
    add("BATC raw=%d.%02d chg/full=%d.%02d volt=%dmV est=%d.%02d pick=%c hold=%d ok=%d wait=%d\n",(int)(e[0]/100),(int)(e[0]<0?0:e[0]%100),(int)(e[1]/100),(int)(e[1]<0?0:e[1]%100),(int)e[4],
     (int)(e[2]/100),(int)(e[2]<0?0:e[2]%100),(int)(e[3]?e[3]:'-'),(int)e[6],(int)e[7],(int)e[5]);}}
  /* Page 3 is full (3072 characters, 71 lines of 63): the thread CPU rows THW/THR moved to page 2. */
  add("VOL+ next page, VOL- previous page, hold both to close.\n");return used;
 }
 if(page==1){
  /* Page 2: where the time goes. Kernel submit costs, then the compositor's own timing rows (backboardd streams them). */
  add("MEIZU GPU TIMING %s (page 2 of 4)\n",build);
  {uint64_t abs=0,ns=0;clock_get_uptime(&abs);absolutetime_to_nanoseconds(abs,&ns);
   add("UP %llus (divide the totals below by this for busy fractions and rates)\n",(unsigned long long)(ns/1000000000ull));}
  uint64_t c[12];for(unsigned i=0;i<12;i++)c[i]=__atomic_load_n(&native_adreno_submit_cost[i],__ATOMIC_RELAXED);
  auto mean=[](uint64_t total,uint64_t n){return (unsigned long long)(n?total/n:0);};
  add("K submit n=%llu mean=%lluus max=%lluus\n",(unsigned long long)c[0],mean(c[1],c[0]),(unsigned long long)c[2]);
  add("K cache-publish n=%llu mean=%lluus max=%lluus\n",(unsigned long long)c[6],mean(c[7],c[6]),(unsigned long long)c[8]);
  add("K reassert-wc n=%llu mean=%lluus max=%lluus\n",(unsigned long long)c[3],mean(c[4],c[3]),(unsigned long long)c[5]);
  {const unsigned long long n=native_adreno_lock_stat[0];uint64_t w=0,wm=0,h=0,hm=0;absolutetime_to_nanoseconds(native_adreno_lock_stat[1],&w);absolutetime_to_nanoseconds(native_adreno_lock_stat[2],&wm);
   absolutetime_to_nanoseconds(native_adreno_lock_stat[3],&h);absolutetime_to_nanoseconds(native_adreno_lock_stat[4],&hm);
   add("K issuer lock n=%llu wait mean=%lluus max=%lluus hold mean=%lluus max=%lluus | fast polls %llu\n",n,(unsigned long long)(n?w/n/1000:0),(unsigned long long)(wm/1000),(unsigned long long)(n?h/n/1000:0),(unsigned long long)(hm/1000),(unsigned long long)native_adreno_poll_fast);
   static const char *const nm[20]={"?","Query","BoAlloc","BoMap","BoFree","Submit","Wait","Time","Status","SetMeta","GetMeta","NewQ","CloseQ","CpuMap","CpuUnmap","DevInfo","Import","Batch","m18","other"};
   add("K longest hold: lock site line %u, %s | client-close pieces %llu\n",(unsigned)(native_adreno_lock_where&0xffffffffu),nm[(native_adreno_lock_where>>32)<20?(unsigned)(native_adreno_lock_where>>32):19],(unsigned long long)native_adreno_close_pieces);
   unsigned top[3]={99,99,99};
   for(unsigned r=0;r<3;r++){uint64_t best=0;for(unsigned m=0;m<20;m++){if(m==top[0]||m==top[1])continue;if(native_adreno_lock_method[m][1]>best){best=native_adreno_lock_method[m][1];top[r]=m;}}}
   char t[3][64];
   for(unsigned r=0;r<3;r++){t[r][0]=0;if(top[r]>=20)continue;const unsigned long long cnt=native_adreno_lock_method[top[r]][0];uint64_t tot=0,mx=0;
    absolutetime_to_nanoseconds(native_adreno_lock_method[top[r]][1],&tot);absolutetime_to_nanoseconds(native_adreno_lock_method[top[r]][2],&mx);
    snprintf(t[r],sizeof t[r],"%s n=%llu mean=%lluus max=%lluus",nm[top[r]],cnt,(unsigned long long)(cnt?tot/cnt/1000:0),(unsigned long long)(mx/1000));}
   add("K hold by method: %s | %s | %s\n",t[0],t[1],t[2]);
   {const unsigned long long sn=native_adreno_submit_phase[0];uint64_t a1=0,a2=0,a3=0;absolutetime_to_nanoseconds(native_adreno_submit_phase[1],&a1);
    absolutetime_to_nanoseconds(native_adreno_submit_phase[2],&a2);absolutetime_to_nanoseconds(native_adreno_submit_phase[3],&a3);
    add("K submit hold split n=%llu: gate+prepare %lluus, dispatch %lluus, after dispatch %lluus (means) | normalize fast %llu full %llu\n",sn,(unsigned long long)(sn?a1/sn/1000:0),(unsigned long long)(sn?a2/sn/1000:0),(unsigned long long)(sn?a3/sn/1000:0),(unsigned long long)meizu21_normalize_stat[0],(unsigned long long)meizu21_normalize_stat[1]);}
   {char bt[2][72];static const char *const bn[2]={"BoMap","BoAlloc"};
    for(unsigned i=0;i<2;i++){const unsigned long long bc=native_adreno_bo_phase[i][0];uint64_t x1=0,x2=0,x3=0;
     absolutetime_to_nanoseconds(native_adreno_bo_phase[i][1],&x1);absolutetime_to_nanoseconds(native_adreno_bo_phase[i][2],&x2);absolutetime_to_nanoseconds(native_adreno_bo_phase[i][3],&x3);
     snprintf(bt[i],sizeof bt[i],"%s n=%llu gate+prepare %lluus dispatch %lluus after %lluus",bn[i],bc,(unsigned long long)(bc?x1/bc/1000:0),(unsigned long long)(bc?x2/bc/1000:0),(unsigned long long)(bc?x3/bc/1000:0));}
    add("K BO hold split (means): %s | %s\n",bt[0],bt[1]);}}
  add("K vm objects %llu (peak %llu of 4096) spans %llu (peak %llu of %llu) | full: objects %llu spans %llu | wc clean passes %llu\n",(unsigned long long)native_adreno_vm_stat[5],(unsigned long long)native_adreno_vm_stat[0],(unsigned long long)native_adreno_vm_stat[6],(unsigned long long)native_adreno_vm_stat[1],(unsigned long long)native_adreno_vm_stat[2],(unsigned long long)native_adreno_vm_stat[3],(unsigned long long)native_adreno_vm_stat[4],(unsigned long long)native_adreno_vm_stat[7]);
  add("K reassert walked %llu pages in total = %llu per submit | lazy-skip=%llu surprise=%llu\n",(unsigned long long)__atomic_load_n(&native_adreno_reassert_pages,__ATOMIC_RELAXED),(unsigned long long)(c[3]?__atomic_load_n(&native_adreno_reassert_pages,__ATOMIC_RELAXED)/c[3]:0),(unsigned long long)native_adreno_wc_lazy[0],(unsigned long long)native_adreno_wc_lazy[1]);
  add("K desktop submits=%llu waits=%llu fence=%llu errors=%llu\n",gMeizu21DesktopSubmits,gMeizu21DesktopWaits,gMeizu21DesktopLastFence,gMeizu21DesktopSubmitErrors);
  /* Is the cache maintenance on every submission really happening? mode 2 = the GPU proved coherent this boot and
   * write-back inner-shareable mappings are skipped; skips[] count what was skipped; nc-import-fallbacks are imports
   * that had to stay non-coherent and are still cleaned and invalidated at every submission. */
  add("CO mode=%u skips=%u/%u/%u/%u nc-import-fallbacks=%u\n",native_adreno_io_coherent,native_adreno_coherent_skips[0],native_adreno_coherent_skips[1],native_adreno_coherent_skips[2],native_adreno_coherent_skips[3],native_adreno_coherent_import_fallbacks);
  add("WC audits=%u lines=%u dirty=%u stale=%u err=%x reset=%u distrusted=%u\n",native_adreno_wc_audit[0],native_adreno_wc_audit[1],native_adreno_wc_audit[2],native_adreno_wc_audit[3],native_adreno_wc_audit[4],native_adreno_wc_audit[5],native_adreno_wc_distrusted);
  add("SB submits=%llu buffers=%llu peak=%llu over16=%llu | FW waits=%u timeouts=%u\n",(unsigned long long)native_adreno_submit_batches[0],(unsigned long long)native_adreno_submit_batches[1],(unsigned long long)native_adreno_submit_batches[2],(unsigned long long)native_adreno_submit_batches[3],native_adreno_fence_wait[0],native_adreno_fence_wait[1]);
  static const char *const wanted[]={"RATE","S c","TU mode","T pipeline","G commit","GPU timestamp","HOST submit","API draw","API pass","L1 ","L2 ","L3 ","THW1","THW2","ENC on","ENC off","J scheduled","J completed","J resource wait","J surface","BO reuse"};
  for(const char *prefix:wanted)for(unsigned i=0;i<48;i++)
   if(native_adreno_metal_rows[i][0] && !strncmp(native_adreno_metal_rows[i],prefix,strlen(prefix))){add("%.90s\n",native_adreno_metal_rows[i]);break;}
  add("VOL+ next page, VOL- previous page, hold both to close.\n");return used;
 }
 add("MEIZU DESKTOP GPU DIAGNOSTIC %s\nservice=%u dying=%u running=%u opens=%u bad=%u busy=%u\n",build,g.published,g.dying,native_adreno_board_running(),native_adreno_metal_diag.opens,native_adreno_metal_diag.bad,native_adreno_metal_diag.busy);
 const char *names[]={"backboardd","SpringBoard","chronod","mediaserverd"};
 for(unsigned i=0;i<4;i++){
  MeizuUiExit e={};if(!meizu_ui_exit_snapshot(i,&e))continue;
  add("UI EXIT %s count=%u pid=%u status=%x ns=%u code=%llx fallback=%u\n",names[i],e.count,e.pid,e.status,e.reason_namespace,e.reason_code,e.disabled);
  if(e.exception)add("  exception=%llu code=%llx addr=%llx\n",e.exception,e.code,e.address);
  if(e.pc)add("  pc=%llx lr=%llx slide=%llx\n",e.pc,e.lr,e.slide);
  if(e.frame_count){add("  ABORT BT:");for(unsigned j=0;j<e.frame_count && j<12;j++)add(" %llx",e.frames[j]);add("\n");}
  if(e.description[0])add("  %.383s\n",e.description);
 }
 add("plugin attach=%u MAC=%x filter=%x type=%x\n",native_adreno_metal_diag.attach_status,native_adreno_metal_diag.chk_macf,native_adreno_metal_diag.chk_res,native_adreno_metal_diag.chk_type);
 add("desktop submits=%llu waits=%llu submit-errors=%llu fence=%llu\n",gMeizu21DesktopSubmits,gMeizu21DesktopWaits,gMeizu21DesktopSubmitErrors,gMeizu21DesktopLastFence);
 add("mount failure: stage=%u error=%x slot=%u count=%u\n",native_adreno_mount_fail[0],native_adreno_mount_fail[1],native_adreno_mount_fail[2],native_adreno_mount_fail[3]);
 for(const auto&e:meizu_gpu_render_failures)if(e.name[0] && e.count){
  add("RENDER %s errors=%u\n  first: %.255s\n",e.name,e.count,e.first);
  if(strcmp(e.first,e.last))add("  last: %.255s\n",e.last);
 }
 add("Metal discovery readers:");for(const auto&e:native_adreno_metal_askers)if(e.name[0])add(" %.19s(%u)",e.name,e.reads);add("\n");
 add("markers:");unsigned total=native_adreno_metal_diag.marks_total;
 for(unsigned i=total>16?total-16:0;i<total;i++)add(" %x",native_adreno_metal_diag.marks[i&15]);add("\n");
 add("bridge: %.63s\nresult: %.63s\n",native_adreno_metal_diag.report,native_adreno_metal_diag.report2);
 for(unsigned i=40;i<48;i++)if(native_adreno_metal_rows[i][0])add("%.90s\n",native_adreno_metal_rows[i]);
 for(unsigned i=0;i<40;i++)if(!strncmp(native_adreno_metal_rows[i],"ERR",3) || !strncmp(native_adreno_metal_rows[i],"S c",3))add("%.90s\n",native_adreno_metal_rows[i]);
 for(const auto&e:native_adreno_client_text)if(e.name[0])add("%.19s: %.63s\n",e.name,e.text);
 for(const auto&e:native_adreno_client_log)if(e.name[0])add("%.19s opens=%u closes=%u refused=%u last=%x slot=%u\n",e.name,e.opens,e.closes,e.refused,e.last_refusal,e.slot);
 add("VOL+ next page, VOL- previous page, hold both to close.\n");return used;
}

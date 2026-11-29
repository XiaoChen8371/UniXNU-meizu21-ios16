  int diag=0;PE_parse_boot_argn("meizu_hardware_diag",&diag,sizeof(diag));
  if(diag==1){
    IOLog("\nMEIZU HARDWARE DIAG: GPU + POWER/VOLUME KEYS ONLY\nNo system root mount, no launchd, no userdata access.\n");
    meizu_keys_start();
    meizuGpuMemoryStart();
    IOLog("GPU RESULT: memory=%u CP-writebacks=%u image=%u frames=%u VM-phase=%u\n",gMeizuGpu.ready,MeizuCp::ring.writebacks,MeizuCp::imageDone,MeizuSubmit::frames,MeizuVm::phase);
    IOLog("\n=== GPU TEST RETURNED: END OF STARTUP ===\nPress POWER / VOL+ / VOL-: each must produce DOWN and UP.\nThis screen stays here; no iOS boot or automatic reboot.\n");
    for(;;)IOSleep(1000);
  }

// SPDX-License-Identifier: BSD-2-Clause-Patent
// Static process 1 for native DarwinBoot/HFSX qualification, no libc or dyld.
static long call(long n,long a,long b,long c){
 register long x16 __asm__("x16")=n,x0 __asm__("x0")=a,x1 __asm__("x1")=b,x2 __asm__("x2")=c;
 __asm__ volatile("svc #0x80":"+r"(x0):"r"(x16),"r"(x1),"r"(x2):"memory","cc");return x0;
}
__attribute__((noreturn)) void _start(void){
 static const char message[]="\nMEIZU NATIVE: DarwinBoot -> XNU Darwin22 -> HFSX -> process 1 PASS\n";
 long fd=call(5,(long)"/dev/console",2,0);if(fd<0)fd=1;
 call(4,fd,(long)message,sizeof(message)-1);
 for(;;){for(volatile unsigned long i=0;i<100000000;i++);call(4,fd,(long)"native process 1 alive\n",23);}
}

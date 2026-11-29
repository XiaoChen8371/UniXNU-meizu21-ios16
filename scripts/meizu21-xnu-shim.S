/* Meizu bring-up: append FD then XNUP, copy each to its measured reservation.
 * Match the tested baseline's Linux ARM64 header and retain x0 (stock DTB).
 */
_Head:
  adr x11, _Payload
  b _Relocate
  .quad FD_BASE
  .quad FD_SIZE + PAYLOAD_SIZE + (_Payload - _Head)
  .quad 0
  .quad 0
  .quad 0
  .quad 0
  .ascii "ARM\x64"
  .long 0

_Relocate:
  /* ABL can place this image inside the eventual FD destination. Run the
   * copier from the payload's reserved panic-log tail, so memmove cannot
   * replace the instructions that are still executing. */
  adr x13, _Head
  ldr x14, =0xf3700000
  ldr x15, =(_Payload - _Head)
_CopyShim:
  ldp x2, x3, [x13], #16
  stp x2, x3, [x14], #16
  subs x15, x15, #16
  b.ne _CopyShim
  dsb sy
  mrs x9, ctr_el0
  ubfx x9, x9, #16, #4
  mov x10, #4
  lsl x9, x10, x9
  ldr x8, =0xf3700000
  mov x7, x14
_CleanShim:
  dc cvac, x8
  add x8, x8, x9
  cmp x8, x7
  b.lo _CleanShim
  dsb sy
  ic iallu
  dsb sy
  isb
  ldr x16, =0xf3700000 + (_Start - _Head)
  br x16
_Start:
  /* Relocate XNUP first: moving the FD can overwrite its old location. */
  ldr x6, =FD_SIZE
  add x4, x11, x6
  ldr x5, =0xf0000000
  ldr x6, =PAYLOAD_SIZE
  adr x12, _CopyFd
  b _Move
_CopyFd:
  mov x4, x11
  ldr x5, =FD_BASE
  ldr x6, =FD_SIZE
  adr x12, _Publish
_Move:
  /* memmove, including overlapping destinations above the source. */
  cmp x4, x5
  b.eq _Moved
  b.hi _Forward
  add x7, x4, x6
  cmp x5, x7
  b.hs _Forward
  add x4, x4, x6
  add x5, x5, x6
_Backward:
  ldp x2, x3, [x4, #-16]!
  stp x2, x3, [x5, #-16]!
  subs x6, x6, #16
  b.ne _Backward
  b _Moved
_Forward:
  ldp x2, x3, [x4], #16
  stp x2, x3, [x5], #16
  subs x6, x6, #16
  b.ne _Forward
_Moved:
  br x12
_Publish:
  dsb sy
  mrs x9, ctr_el0
  ubfx x9, x9, #16, #4
  mov x10, #4
  lsl x9, x10, x9
  ldr x8, =FD_BASE
  ldr x7, =FD_SIZE
  add x7, x8, x7
  adr x12, _PublishPayload
  b _Clean
_PublishPayload:
  ldr x8, =0xf0000000
  ldr x7, =PAYLOAD_SIZE
  add x7, x8, x7
  adr x12, _Entry
_Clean:
  dc cvac, x8
  add x8, x8, x9
  cmp x8, x7
  b.lo _Clean
  dsb sy
  br x12
_Entry:
#ifdef MEIZU21_OPTICAL_LOG
  // Discard the previous boot's firmware capture before the first log write.
  ldr x6, =0xf3400000
  stp xzr, xzr, [x6]
  dc cvac, x6
#endif
  ic iallu
  dsb sy
  isb
  ldr x5, =FD_BASE
  br x5
  .ltorg
  .balign 16
_Payload:

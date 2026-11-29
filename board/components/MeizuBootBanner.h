/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* UEFI Simple Text Output: SetAttribute is the sixth protocol slot. */
struct mz_banner_text_output {
 void *slots[5];
 efi_status (EFIAPI *set_attribute)(efi_text_output *,uint64_t);
};
static void meizu_boot_banner(void)
{
 if(ST->con_out)((struct mz_banner_text_output *)ST->con_out)->set_attribute(ST->con_out,14);
 print("\n\n");
 print("    $$$    $$$$$$   $$$$$$$      $$   $$       $$$$$   $$   $$\n");
 print("   $$ $$   $$   $$  $$           $$   $$      $$   $$  $$  $$ \n");
 print("  $$   $$  $$   $$  $$           $$   $$      $$   $$  $$ $$  \n");
 print("  $$$$$$$  $$$$$$   $$$$$        $$   $$      $$   $$  $$$$   \n");
 print("  $$   $$  $$ $$    $$           $$   $$      $$   $$  $$ $$  \n");
 print("  $$   $$  $$  $$   $$           $$   $$      $$   $$  $$  $$ \n");
 print("  $$   $$  $$   $$  $$$$$$$       $$$$$        $$$$$   $$   $$\n\n");
 BS->stall(2000000);
 if(ST->con_out)((struct mz_banner_text_output *)ST->con_out)->set_attribute(ST->con_out,7);
}

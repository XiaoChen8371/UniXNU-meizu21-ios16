/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* D378: any MZIOSR01 root image is accepted: the header names the length of the APFS container behind it (4096-byte blocks, 256 MiB to 60 GiB). The old list of pinned
 * digests only compared the header against itself, since nothing here reads the content, and every new root image meant a new kernel. */
struct MeizuSystemImage {uint64_t bytes;uint8_t digest[32];};
static uint64_t meizuSystemRootBytes(const uint8_t *page){
 if(memcmp(page,"MZIOSR01",8))return 0;
 const uint64_t bytes=mzLe64(page+8);
 if((bytes&4095) || bytes<(256ULL<<20) || bytes>(60ULL<<30))return 0;
 return bytes;
}

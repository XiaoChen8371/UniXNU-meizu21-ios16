// Host test of AirReflection.h: prints every visible function's signature; argument: metallib paths.
#include "AirReflection.h"
#include <stdio.h>
#include <stdlib.h>
static std::string text(const nbair::Type &t) {
 std::string s = t.typeName + "#" + std::to_string(t.dataType);
 if (!t.members.empty()) { s += "{"; for (auto &m : t.members) s += m.name + ":" + text(m.type) + ";"; s += "}"; }
 return s;
}
int main(int argc, char **argv) {
 unsigned good = 0, bad = 0;
 for (int p = 1; p < argc; p++) {
  FILE *in = fopen(argv[p], "rb"); if (!in) return 2;
  std::vector<uint8_t> file; int c; while ((c = fgetc(in)) != EOF) file.push_back((uint8_t)c); fclose(in);
  uint64_t at; memcpy(&at, file.data() + 24, 8); uint32_t n; memcpy(&n, file.data() + at, 4); at += 4;
  for (uint32_t i = 0; i < n; i++) {
   uint32_t size; memcpy(&size, file.data() + at, 4);
   std::string name; uint8_t kind = 0;
   for (size_t t = at + 4; memcmp(file.data() + t, "ENDT", 4);) { uint16_t l; memcpy(&l, file.data() + t + 4, 2);
    if (!memcmp(file.data() + t, "NAME", 4)) name = (const char *)file.data() + t + 6;
    if (!memcmp(file.data() + t, "TYPE", 4)) kind = file[t + 6];
    t += 6 + l; }
   at += size;
   if (kind != 4) continue;
   nbair::Signature s; const char *why = "";
   if (!nbair::signatureOf(file.data(), file.size(), name.c_str(), s, &why)) { bad++; printf("REFUSED %s: %s\n", name.c_str(), why); continue; }
   good++;
   printf("%s -> %s (", name.c_str(), s.returns ? text(s.result).c_str() : "void");
   for (auto &a : s.arguments) printf("%s %s, ", text(a.type).c_str(), a.name.c_str());
   printf(")\n");
  }
  // damaged input must be refused, never read out of bounds
  srand(1);
  for (int round = 0; round < 300; round++) {
   std::vector<uint8_t> broken = file;
   for (int k = 0; k < 64; k++) broken[(size_t)rand() % broken.size()] ^= (uint8_t)(1u << (rand() % 8));
   if (round % 3 == 0) broken.resize((size_t)rand() % broken.size() + 1);
   std::vector<uint8_t> exact(broken.begin(), broken.end());
   nbair::Signature s; const char *why = "";
   nbair::signatureOf(exact.data(), exact.size(), "_pf_kickLightKernel_neg", s, &why);
   nbair::signatureOf(exact.data(), exact.size(), "_pf_sobelH", s, &why);
  }
 }
 fprintf(stderr, "signatures %u refused %u fuzz ok\n", good, bad);
 return bad ? 1 : 0;
}

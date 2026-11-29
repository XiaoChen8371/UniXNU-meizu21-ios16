// D427: a visible function's signature from its metallib's reflection records (header extension 'RLST', function entry tag 'RFLT').
// A record is: u32 size, 'RBUF', u32 length, then a FlatBuffer with identifier 'AIRR'. The root's field 1 is a vector of nodes, each a union
// {u8 tag, value table}. Node 0 is the function {name, signature{return node, argument nodes}}. Tags, as matched against the AIR metadata of
// all 135 visible functions of PortraitFilters: 0x02 argument{type node, name}, 0x0e float, 0x11 vector{size, align, element, count},
// 0x12 sampler, 0x04 (as a type) texture, 0x16 pointer, 0x1c struct{size, align, -, name, member nodes},
// 0x1b member{offset, size, type node, name}. Anything else is refused. Plain C++, so that it is tested on the build host.
#pragma once
#include <stdint.h>
#include <string.h>
#include <string>
#include <vector>

namespace nbair {
// MTLDataType numbers
enum : uint32_t { kNone = 0, kStruct = 1, kFloat = 3, kTexture = 58, kSampler = 59, kPointer = 60 };
struct Type { uint32_t dataType = kNone; std::string typeName; struct Member; std::vector<Member> members; };
struct Type::Member { std::string name; Type type; };
struct Argument { std::string name; Type type; };
struct Signature { bool returns = false; Type result; std::vector<Argument> arguments; };

struct Buffer {
 const uint8_t *b; size_t n; bool ok = true;
 uint32_t u32(size_t at) { uint32_t v = 0; if (at > n || n - at < 4) { ok = false; return 0; } memcpy(&v, b + at, 4); return v; }
 uint16_t u16(size_t at) { uint16_t v = 0; if (at > n || n - at < 2) { ok = false; return 0; } memcpy(&v, b + at, 2); return v; }
 // the position of a table's field, 0 when the table leaves it out
 size_t field(size_t table, unsigned k) {
  const int64_t vtable = (int64_t)table - (int32_t)u32(table);
  if (!ok || vtable < 0 || (uint64_t)vtable >= n) { ok = false; return 0; }
  const uint16_t bytes = u16((size_t)vtable);
  if (4 + 2 * (size_t)k + 2 > bytes) return 0;
  const uint16_t at = u16((size_t)vtable + 4 + 2 * k);
  return at ? table + at : 0;
 }
 size_t follow(size_t at) { return at ? at + u32(at) : (ok = false, 0); }
 uint32_t number(size_t table, unsigned k) { const size_t at = field(table, k); return at ? u32(at) : 0; }
 std::string text(size_t table, unsigned k) {
  const size_t at = field(table, k); if (!at) return std::string();
  const size_t s = follow(at); const uint32_t length = u32(s);
  if (!ok || length > 512 || s + 4 > n || n - (s + 4) < length) { ok = false; return std::string(); }
  return std::string((const char *)b + s + 4, length);
 }
 std::vector<uint32_t> list(size_t table, unsigned k) {
  std::vector<uint32_t> out; const size_t at = field(table, k); if (!at) return out;
  const size_t v = follow(at); const uint32_t count = u32(v);
  if (!ok || count > 4096) { ok = false; return out; }
  for (uint32_t i = 0; i < count && ok; i++) out.push_back(u32(v + 4 + 4 * (size_t)i));
  return out;
 }
};

struct Nodes {
 Buffer &f; size_t vector; uint32_t count;
 bool node(uint32_t i, uint8_t &tag, size_t &value) {
  if (i >= count) return false;
  const size_t entry = f.follow(vector + 4 + 4 * (size_t)i);
  const size_t t = f.field(entry, 0), v = f.field(entry, 1);
  if (!f.ok || !t || !v || t >= f.n) return false;
  tag = f.b[t]; value = f.follow(v); return f.ok;
 }
 bool type(uint32_t i, Type &out, unsigned depth) {
  uint8_t tag; size_t v;
  if (depth > 6 || !node(i, tag, v)) return false;
  switch (tag) {
  case 0x0e: out.dataType = kFloat; out.typeName = "float"; return true;
  case 0x11: {
   Type element; const uint32_t lanes = f.number(v, 4);
   if (!type(f.number(v, 3), element, depth + 1) || element.dataType != kFloat || lanes < 2 || lanes > 4) return false;
   out.dataType = kFloat + lanes - 1; out.typeName = "float" + std::to_string(lanes); return true;
  }
  case 0x04: out.dataType = kTexture; out.typeName = "texture"; return i != 0;
  case 0x12: out.dataType = kSampler; out.typeName = "sampler"; return true;
  case 0x16: out.dataType = kPointer; out.typeName = "pointer"; return true;
  case 0x1c: {
   out.dataType = kStruct; out.typeName = f.text(v, 3);
   for (uint32_t m : f.list(v, 4)) {
    uint8_t mt; size_t mv; Type::Member member;
    if (!node(m, mt, mv) || mt != 0x1b) return false;
    member.name = f.text(mv, 3);
    if (!type(f.number(mv, 2), member.type, depth + 1)) return false;
    out.members.push_back(member);
   }
   return f.ok && !out.typeName.empty();
  }
  default: return false;
  }
 }
};

// The record's FlatBuffer, parsed. 'why' says what was refused.
static inline bool parseRecord(const uint8_t *data, size_t length, const char *name, Signature &out, const char **why) {
 Buffer f{data, length};
 if (length < 12 || memcmp(data + 4, "AIRR", 4)) { *why = "not an AIRR buffer"; return false; }
 const size_t root = f.u32(0);
 const size_t at = f.field(root, 1); const size_t vector = at ? f.follow(at) : 0;
 const uint32_t count = vector ? f.u32(vector) : 0;
 if (!f.ok || !count || count > 4096) { *why = "no node list"; return false; }
 Nodes nodes{f, vector, count};
 uint8_t tag; size_t v;
 if (!nodes.node(0, tag, v) || tag != 0x04 || f.text(v, 0) != name) { *why = "node 0 is not this function"; return false; }
 const size_t s = f.field(v, 1);
 if (!s) { *why = "no signature"; return false; }
 const size_t signature = f.follow(s);
 if (f.field(signature, 0)) {
  if (!nodes.type(f.number(signature, 0), out.result, 0)) { *why = "return type not known"; return false; }
  out.returns = true;
 }
 for (uint32_t a : f.list(signature, 1)) {
  uint8_t at_; size_t av; Argument argument;
  if (!nodes.node(a, at_, av) || at_ != 0x02) { *why = "argument node of another kind"; return false; }
  argument.name = f.text(av, 1);
  if (!nodes.type(f.number(av, 0), argument.type, 0)) { *why = "argument type not known"; return false; }
  out.arguments.push_back(argument);
 }
 if (!f.ok) { *why = "out of bounds"; return false; }
 return true;
}

// The visible function 'name' of a metallib.
static inline bool signatureOf(const uint8_t *file, size_t length, const char *name, Signature &out, const char **why) {
 *why = "not a metallib";
 if (!file || !name || length < 88 || memcmp(file, "MTLB", 4)) return false;
 uint64_t listAt, publicAt; memcpy(&listAt, file + 24, 8); memcpy(&publicAt, file + 40, 8);
 if (listAt > length - 4 || publicAt > length) return false;
 uint32_t count; memcpy(&count, file + listAt, 4);
 size_t at = (size_t)listAt + 4; uint64_t record = 0; bool found = false, reflected = false;
 for (uint32_t i = 0; i < count; i++) {
  uint32_t size; if (at > length - 4) return false;
  memcpy(&size, file + at, 4);
  if (size < 8 || size > length - at) return false;
  const size_t end = at + size; std::string entry; uint64_t offset = 0; uint8_t kind = 0xff; bool has = false;
  for (size_t t = at + 4; t + 4 <= end && memcmp(file + t, "ENDT", 4);) {
   if (t + 6 > end) return false;
   uint16_t n; memcpy(&n, file + t + 4, 2); const uint8_t *value = file + t + 6;
   if (n > end - (t + 6)) return false;
   if (!memcmp(file + t, "NAME", 4)) entry.assign((const char *)value, strnlen((const char *)value, n));
   else if (!memcmp(file + t, "TYPE", 4) && n) kind = value[0];
   else if (!memcmp(file + t, "RFLT", 4) && n >= 8) { memcpy(&offset, value, 8); has = true; }
   t += 6 + n;
  }
  if (!found && entry == name) {
   if (kind != 4) { *why = "not a visible function"; return false; }
   found = true; reflected = has; record = offset;
  }
  at = end;
 }
 if (!found) { *why = "no such function"; return false; }
 if (!reflected) { *why = "no reflection record"; return false; }
 // the header extension after the function list
 uint64_t section = 0, bytes = 0;
 if (at + 4 <= length && !memcmp(file + at, "ENDT", 4)) at += 4;
 while (at + 6 <= publicAt && memcmp(file + at, "ENDT", 4)) {
  uint16_t n; memcpy(&n, file + at + 4, 2);
  if (n > publicAt - (at + 6)) break;
  if (!memcmp(file + at, "RLST", 4) && n >= 16) { memcpy(&section, file + at + 6, 8); memcpy(&bytes, file + at + 14, 8); }
  at += 6 + n;
 }
 if (!bytes || section > length || bytes > length - section || bytes < 16) { *why = "no reflection section"; return false; }
 const uint64_t start = record ? record : 4;   // the section begins with the record count
 if (start > bytes - 16) { *why = "record outside the section"; return false; }
 const uint8_t *r = file + section + start; uint32_t size; memcpy(&size, r, 4);
 if (size < 16 || size > bytes - start || memcmp(r + 4, "RBUF", 4)) { *why = "not a record"; return false; }
 for (size_t k = 12; k + 8 <= size && k <= 80; k++)   // the buffer begins 4 bytes before its identifier, after 0 to 12 bytes or more of alignment padding
  if (!memcmp(r + k + 4, "AIRR", 4)) return parseRecord(r + k, size - k, name, out, why);
 *why = "no AIRR identifier"; return false;
}
}

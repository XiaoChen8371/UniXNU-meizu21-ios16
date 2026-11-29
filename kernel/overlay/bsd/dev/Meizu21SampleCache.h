// SPDX-License-Identifier: MIT
// The caller serializes access and supplies memcpy/string declarations.
#ifndef MEIZU21_SAMPLE_CACHE_H
#define MEIZU21_SAMPLE_CACHE_H
enum { Meizu21SampleSlots = 3, Meizu21SampleBytes = 4096 };
struct Meizu21SampleCache {
    char data[Meizu21SampleSlots][Meizu21SampleBytes];
    unsigned used[Meizu21SampleSlots], dropped[Meizu21SampleSlots];
    unsigned next, count;
};
static inline void meizu21SampleBegin(struct Meizu21SampleCache *cache) {
    unsigned slot = cache->next;
    cache->used[slot] = cache->dropped[slot] = 0;
    cache->next = (slot + 1) % Meizu21SampleSlots;
    if (cache->count < Meizu21SampleSlots) ++cache->count;
}
static inline void meizu21SampleAppend(struct Meizu21SampleCache *cache, const char *text, unsigned bytes) {
    if (!cache->count || !text || !bytes) return;
    unsigned slot = (cache->next + Meizu21SampleSlots - 1) % Meizu21SampleSlots;
    if (bytes > Meizu21SampleBytes - cache->used[slot]) {
        cache->dropped[slot] = 1;
        return; // Never store a partial frame-pointer row.
    }
    memcpy(cache->data[slot] + cache->used[slot], text, bytes);
    cache->used[slot] += bytes;
}
static inline unsigned meizu21SampleCopy(const struct Meizu21SampleCache *cache, char *out, unsigned capacity) {
    static const char truncated[] = "SMP CACHE truncated: later thread rows omitted\n";
    if (!out) return 0;
    unsigned used = 0;
    unsigned first = (cache->next + Meizu21SampleSlots - cache->count) % Meizu21SampleSlots;
    for (unsigned i = 0; i < cache->count; ++i) {
        unsigned slot = (first + i) % Meizu21SampleSlots;
        unsigned need = cache->used[slot] + (cache->dropped[slot] ? sizeof(truncated) - 1 : 0);
        if (need > capacity - used) break;
        memcpy(out + used, cache->data[slot], cache->used[slot]);
        used += cache->used[slot];
        if (cache->dropped[slot]) {
            memcpy(out + used, truncated, sizeof(truncated) - 1);
            used += sizeof(truncated) - 1;
        }
    }
    return used;
}
#endif

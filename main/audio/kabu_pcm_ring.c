#include "kabu_pcm_ring.h"

#include <string.h>

bool kabu_pcm_ring_init(kabu_pcm_ring_t *ring, uint8_t *storage, size_t capacity_pow2)
{
    if (!ring || !storage || capacity_pow2 < 64 || (capacity_pow2 & (capacity_pow2 - 1)) != 0) {
        return false;
    }
    ring->buf = storage;
    ring->capacity = capacity_pow2;
    ring->mask = capacity_pow2 - 1;
    __atomic_store_n(&ring->head, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&ring->tail, 0, __ATOMIC_RELEASE);
    return true;
}

void kabu_pcm_ring_reset(kabu_pcm_ring_t *ring)
{
    if (!ring) {
        return;
    }
    uint32_t h = __atomic_load_n(&ring->head, __ATOMIC_ACQUIRE);
    __atomic_store_n(&ring->tail, h, __ATOMIC_RELEASE);
}

size_t kabu_pcm_ring_used(const kabu_pcm_ring_t *ring)
{
    if (!ring || !ring->buf) {
        return 0;
    }
    uint32_t h = __atomic_load_n(&ring->head, __ATOMIC_ACQUIRE);
    uint32_t t = __atomic_load_n(&ring->tail, __ATOMIC_ACQUIRE);
    return (size_t)(h - t);
}

size_t kabu_pcm_ring_free(const kabu_pcm_ring_t *ring)
{
    if (!ring || !ring->buf) {
        return 0;
    }
    return ring->capacity - kabu_pcm_ring_used(ring);
}

size_t kabu_pcm_ring_write(kabu_pcm_ring_t *ring, const void *data, size_t len)
{
    if (!ring || !ring->buf || !data || len == 0) {
        return 0;
    }
    uint32_t h = __atomic_load_n(&ring->head, __ATOMIC_RELAXED);
    uint32_t t = __atomic_load_n(&ring->tail, __ATOMIC_ACQUIRE);
    size_t avail = ring->capacity - (size_t)(h - t);
    size_t n = (len < avail) ? len : avail;
    if (n == 0) {
        return 0;
    }
    size_t pos = h & ring->mask;
    size_t first = ring->capacity - pos;
    if (first > n) {
        first = n;
    }
    memcpy(ring->buf + pos, data, first);
    if (n > first) {
        memcpy(ring->buf, (const uint8_t *)data + first, n - first);
    }
    __atomic_store_n(&ring->head, h + (uint32_t)n, __ATOMIC_RELEASE);
    return n;
}

size_t kabu_pcm_ring_read(kabu_pcm_ring_t *ring, void *out, size_t len)
{
    if (!ring || !ring->buf || !out || len == 0) {
        return 0;
    }
    uint32_t h = __atomic_load_n(&ring->head, __ATOMIC_ACQUIRE);
    uint32_t t = __atomic_load_n(&ring->tail, __ATOMIC_RELAXED);
    size_t used = (size_t)(h - t);
    size_t n = (len < used) ? len : used;
    if (n == 0) {
        return 0;
    }
    size_t pos = t & ring->mask;
    size_t first = ring->capacity - pos;
    if (first > n) {
        first = n;
    }
    memcpy(out, ring->buf + pos, first);
    if (n > first) {
        memcpy((uint8_t *)out + first, ring->buf, n - first);
    }
    __atomic_store_n(&ring->tail, t + (uint32_t)n, __ATOMIC_RELEASE);
    return n;
}

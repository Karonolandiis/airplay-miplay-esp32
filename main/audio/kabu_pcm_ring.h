#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Single-producer, single-consumer lock-free byte ring buffer.
 * Capacity must be a power of two. */
typedef struct {
    uint8_t *buf;
    size_t capacity;
    size_t mask;
    volatile uint32_t head; /* Producer write offset (monotonic) */
    volatile uint32_t tail; /* Consumer read offset (monotonic) */
} kabu_pcm_ring_t;

bool kabu_pcm_ring_init(kabu_pcm_ring_t *ring, uint8_t *storage, size_t capacity_pow2);
void kabu_pcm_ring_reset(kabu_pcm_ring_t *ring);
size_t kabu_pcm_ring_used(const kabu_pcm_ring_t *ring);
size_t kabu_pcm_ring_free(const kabu_pcm_ring_t *ring);
size_t kabu_pcm_ring_write(kabu_pcm_ring_t *ring, const void *data, size_t len);
size_t kabu_pcm_ring_read(kabu_pcm_ring_t *ring, void *out, size_t len);

#ifdef __cplusplus
}
#endif

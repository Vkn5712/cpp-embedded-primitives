/*
 * ep_pool: a fixed-block memory pool in C99, for code that must not call malloc after start-up.
 *
 * All memory comes from the caller (usually static arrays, see EP_POOL_DEFINE), so the worst case
 * is known at link time. Allocation and release are O(1): free blocks form a LIFO list threaded
 * through a separate index array, so a bug in user code that writes past a block cannot corrupt
 * the free list. Every release is checked: pointers from outside the pool, pointers into the
 * middle of a block and double frees are reported instead of silently corrupting the pool.
 *
 * Not thread-safe: guard it with a lock, or with interrupts disabled on a microcontroller.
 * ep::LockFreePool (include/ep/lockfree_pool.hpp) is the lock-free C++ counterpart.
 */
#ifndef EP_POOL_H
#define EP_POOL_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Every block is aligned to at least this, enough for any scalar type. */
#define EP_POOL_ALIGN 16u
#define EP_POOL_NIL UINT32_MAX

typedef enum {
    EP_OK = 0,
    EP_ERR_ARGS,          /* NULL pointer, zero sizes, or storage too small */
    EP_ERR_FOREIGN,       /* pointer does not belong to this pool */
    EP_ERR_MISALIGNED,    /* pointer is inside the pool but not at the start of a block */
    EP_ERR_DOUBLE_FREE    /* block is already free */
} ep_status;

typedef struct {
    unsigned char *storage;
    size_t block_size;     /* requested size rounded up to EP_POOL_ALIGN */
    uint32_t block_count;
    uint32_t free_head;    /* index of the first free block, or EP_POOL_NIL */
    uint32_t *next;        /* next[i]: the free block after block i */
    uint8_t *in_use;       /* in_use[i]: 1 while block i is allocated */
    uint32_t used;
    uint32_t high_water;   /* most blocks ever in use at once: size the pool from this */
} ep_pool;

/* Rounds a block size up to the pool's alignment. */
#define EP_POOL_BLOCK_SIZE(size) ((((size) + EP_POOL_ALIGN - 1u) / EP_POOL_ALIGN) * EP_POOL_ALIGN)

/*
 * Declares the static storage for a pool of `count` blocks of `size` bytes, and the pool itself.
 * Then: ep_pool_init_static(name);
 */
#define EP_POOL_DEFINE(name, size, count)                                                        \
    static union {                                                                               \
        unsigned char bytes[EP_POOL_BLOCK_SIZE(size) * (count)];                                 \
        long double align_ld;                                                                    \
        void *align_ptr;                                                                         \
        unsigned long long align_ull;                                                            \
    } name##_storage;                                                                            \
    static uint32_t name##_next[(count)];                                                        \
    static uint8_t name##_in_use[(count)];                                                       \
    static ep_pool name
#define ep_pool_init_static(name)                                                                \
    ep_pool_init(&(name), (name##_storage).bytes, sizeof((name##_storage).bytes),               \
                 sizeof((name##_storage).bytes) / (sizeof(name##_next) / sizeof(uint32_t)),    \
                 name##_next, name##_in_use, sizeof(name##_next) / sizeof(uint32_t))

/* Sets up a pool over caller-provided memory. `storage` must be EP_POOL_ALIGN-aligned. */
ep_status ep_pool_init(ep_pool *pool, void *storage, size_t storage_size, size_t block_size,
                       uint32_t *next, uint8_t *in_use, uint32_t block_count);

/* A block of at least block_size bytes, or NULL when every block is in use. */
void *ep_pool_alloc(ep_pool *pool);

/* Returns a block. Anything but EP_OK leaves the pool unchanged. */
ep_status ep_pool_free(ep_pool *pool, void *block);

uint32_t ep_pool_available(const ep_pool *pool);

const char *ep_status_str(ep_status status);

#ifdef __cplusplus
}
#endif

#endif /* EP_POOL_H */

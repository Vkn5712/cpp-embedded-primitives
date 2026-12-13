#include "ep/pool.h"

ep_status ep_pool_init(ep_pool *pool, void *storage, size_t storage_size, size_t block_size,
                       uint32_t *next, uint8_t *in_use, uint32_t block_count) {
    uint32_t i;
    size_t rounded;
    if (pool == NULL || storage == NULL || next == NULL || in_use == NULL || block_size == 0 ||
        block_count == 0 || block_count == EP_POOL_NIL) {
        return EP_ERR_ARGS;
    }
    if (((uintptr_t)storage % EP_POOL_ALIGN) != 0) {
        return EP_ERR_ARGS;
    }
    rounded = EP_POOL_BLOCK_SIZE(block_size);
    if (rounded < block_size || storage_size / rounded < block_count) { /* overflow or too small */
        return EP_ERR_ARGS;
    }
    pool->storage = (unsigned char *)storage;
    pool->block_size = rounded;
    pool->block_count = block_count;
    pool->next = next;
    pool->in_use = in_use;
    for (i = 0; i < block_count; ++i) {
        next[i] = (i + 1 < block_count) ? i + 1 : EP_POOL_NIL;
        in_use[i] = 0;
    }
    pool->free_head = 0;
    pool->used = 0;
    pool->high_water = 0;
    return EP_OK;
}

void *ep_pool_alloc(ep_pool *pool) {
    uint32_t index;
    if (pool == NULL || pool->free_head == EP_POOL_NIL) {
        return NULL;
    }
    index = pool->free_head;
    pool->free_head = pool->next[index];
    pool->next[index] = EP_POOL_NIL;
    pool->in_use[index] = 1;
    if (++pool->used > pool->high_water) {
        pool->high_water = pool->used;
    }
    return pool->storage + (size_t)index * pool->block_size;
}

ep_status ep_pool_free(ep_pool *pool, void *block) {
    uintptr_t start, end, p;
    size_t offset;
    uint32_t index;
    if (pool == NULL || block == NULL) {
        return EP_ERR_ARGS;
    }
    /* Compare as integers: relational operators on pointers into different objects are undefined. */
    start = (uintptr_t)pool->storage;
    end = start + (uintptr_t)pool->block_size * pool->block_count;
    p = (uintptr_t)block;
    if (p < start || p >= end) {
        return EP_ERR_FOREIGN;
    }
    offset = (size_t)(p - start);
    if (offset % pool->block_size != 0) {
        return EP_ERR_MISALIGNED;
    }
    index = (uint32_t)(offset / pool->block_size);
    if (!pool->in_use[index]) {
        return EP_ERR_DOUBLE_FREE;
    }
    pool->in_use[index] = 0;
    pool->next[index] = pool->free_head;
    pool->free_head = index;
    --pool->used;
    return EP_OK;
}

uint32_t ep_pool_available(const ep_pool *pool) {
    return pool == NULL ? 0u : pool->block_count - pool->used;
}

const char *ep_status_str(ep_status status) {
    switch (status) {
    case EP_OK: return "ok";
    case EP_ERR_ARGS: return "invalid arguments";
    case EP_ERR_FOREIGN: return "pointer is not from this pool";
    case EP_ERR_MISALIGNED: return "pointer is not the start of a block";
    case EP_ERR_DOUBLE_FREE: return "block is already free";
    }
    return "unknown status";
}

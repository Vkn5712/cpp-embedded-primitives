/* The pool, used from C99 the way firmware would: static storage, no malloc. */
#include <stdio.h>

#include "ep/pool.h"

typedef struct {
    unsigned id;
    double reading;
} message;

EP_POOL_DEFINE(messages, sizeof(message), 4);

#define CHECK(cond)                                                       \
    do {                                                                  \
        if (!(cond)) {                                                    \
            fprintf(stderr, "%s:%d: check failed: %s\n", __FILE__, __LINE__, #cond); \
            return 1;                                                     \
        }                                                                 \
    } while (0)

int main(void) {
    message *held[4];
    int i;
    CHECK(ep_pool_init_static(messages) == EP_OK);
    CHECK(ep_pool_available(&messages) == 4);
    for (i = 0; i < 4; ++i) {
        held[i] = (message *)ep_pool_alloc(&messages);
        CHECK(held[i] != NULL);
        held[i]->id = (unsigned)i;
    }
    CHECK(ep_pool_alloc(&messages) == NULL);
    CHECK(ep_pool_free(&messages, held[2]) == EP_OK);
    CHECK(ep_pool_free(&messages, held[2]) == EP_ERR_DOUBLE_FREE);
    CHECK(ep_pool_alloc(&messages) == held[2]); /* LIFO: the block just freed comes back first */
    CHECK(messages.high_water == 4);
    puts("pool_c_check: ok");
    return 0;
}

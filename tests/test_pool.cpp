#include <gtest/gtest.h>

#include <cstdint>
#include <set>
#include <vector>

#include "ep/pool.h"

namespace {

struct PoolFixture : ::testing::Test {
    static constexpr uint32_t kCount = 8;
    alignas(EP_POOL_ALIGN) unsigned char storage[EP_POOL_BLOCK_SIZE(24) * kCount]{};
    uint32_t next[kCount]{};
    uint8_t in_use[kCount]{};
    ep_pool pool{};

    void SetUp() override {
        ASSERT_EQ(ep_pool_init(&pool, storage, sizeof storage, 24, next, in_use, kCount), EP_OK);
    }
};

TEST_F(PoolFixture, RoundsBlocksUpToTheAlignment) {
    EXPECT_EQ(pool.block_size, 32u);
    void* block = ep_pool_alloc(&pool);
    EXPECT_EQ(reinterpret_cast<std::uintptr_t>(block) % EP_POOL_ALIGN, 0u);
}

TEST_F(PoolFixture, HandsOutEveryBlockOnceThenNull) {
    std::set<void*> seen;
    for (uint32_t i = 0; i < kCount; ++i) {
        void* block = ep_pool_alloc(&pool);
        ASSERT_NE(block, nullptr);
        EXPECT_TRUE(seen.insert(block).second) << "block handed out twice";
    }
    EXPECT_EQ(ep_pool_alloc(&pool), nullptr);
    EXPECT_EQ(ep_pool_available(&pool), 0u);
}

TEST_F(PoolFixture, BlocksDoNotOverlap) {
    std::vector<unsigned char*> blocks;
    for (uint32_t i = 0; i < kCount; ++i) {
        auto* b = static_cast<unsigned char*>(ep_pool_alloc(&pool));
        std::fill(b, b + 24, static_cast<unsigned char>(i + 1));
        blocks.push_back(b);
    }
    for (uint32_t i = 0; i < kCount; ++i) {
        for (int j = 0; j < 24; ++j) {
            ASSERT_EQ(blocks[i][j], i + 1);
        }
    }
}

TEST_F(PoolFixture, ReusesTheMostRecentlyFreedBlock) {
    void* a = ep_pool_alloc(&pool);
    void* b = ep_pool_alloc(&pool);
    ASSERT_EQ(ep_pool_free(&pool, a), EP_OK);
    ASSERT_EQ(ep_pool_free(&pool, b), EP_OK);
    EXPECT_EQ(ep_pool_alloc(&pool), b);   // LIFO keeps recently used memory warm in cache
    EXPECT_EQ(ep_pool_alloc(&pool), a);
}

TEST_F(PoolFixture, RejectsBadFreesWithoutChangingThePool) {
    void* a = ep_pool_alloc(&pool);
    int on_stack = 0;
    EXPECT_EQ(ep_pool_free(&pool, &on_stack), EP_ERR_FOREIGN);
    EXPECT_EQ(ep_pool_free(&pool, static_cast<unsigned char*>(a) + 4), EP_ERR_MISALIGNED);
    EXPECT_EQ(ep_pool_free(&pool, storage + sizeof storage), EP_ERR_FOREIGN);   // one past the end
    EXPECT_EQ(ep_pool_free(&pool, nullptr), EP_ERR_ARGS);
    EXPECT_EQ(ep_pool_available(&pool), kCount - 1);
    ASSERT_EQ(ep_pool_free(&pool, a), EP_OK);
    EXPECT_EQ(ep_pool_free(&pool, a), EP_ERR_DOUBLE_FREE);
    EXPECT_EQ(ep_pool_available(&pool), kCount);
}

TEST_F(PoolFixture, TracksTheHighWaterMark) {
    void* a = ep_pool_alloc(&pool);
    void* b = ep_pool_alloc(&pool);
    void* c = ep_pool_alloc(&pool);
    ep_pool_free(&pool, b);
    ep_pool_free(&pool, c);
    EXPECT_EQ(pool.used, 1u);
    EXPECT_EQ(pool.high_water, 3u);
    ep_pool_free(&pool, a);
}

TEST(Pool, InitRejectsBadArguments) {
    alignas(EP_POOL_ALIGN) unsigned char storage[64];
    uint32_t next[4];
    uint8_t in_use[4];
    ep_pool pool;
    EXPECT_EQ(ep_pool_init(&pool, storage, sizeof storage, 16, next, in_use, 0), EP_ERR_ARGS);
    EXPECT_EQ(ep_pool_init(&pool, storage, sizeof storage, 0, next, in_use, 4), EP_ERR_ARGS);
    EXPECT_EQ(ep_pool_init(&pool, storage, sizeof storage, 32, next, in_use, 4), EP_ERR_ARGS);  // 128 > 64
    EXPECT_EQ(ep_pool_init(&pool, storage + 1, 63, 8, next, in_use, 4), EP_ERR_ARGS);           // misaligned
    EXPECT_EQ(ep_pool_init(&pool, storage, sizeof storage, 16, nullptr, in_use, 4), EP_ERR_ARGS);
    EXPECT_EQ(ep_pool_init(&pool, storage, sizeof storage, 16, next, in_use, 4), EP_OK);
}

TEST(Pool, StatusStrings) {
    EXPECT_STREQ(ep_status_str(EP_ERR_DOUBLE_FREE), "block is already free");
}

}  // namespace

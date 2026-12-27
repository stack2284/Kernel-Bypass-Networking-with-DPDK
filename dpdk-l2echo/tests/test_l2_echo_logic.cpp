#include "l2_echo_logic.hpp"

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

namespace {

int g_failures = 0;

void check(bool cond, const char *expr, int line)
{
    if (!cond) {
        std::fprintf(stderr, "FAIL line %d: %s\n", line, expr);
        ++g_failures;
    }
}

#define CHECK(expr) check((expr), #expr, __LINE__)

void test_frame_length_check()
{
    CHECK(!l2echo::has_valid_eth_header(0));
    CHECK(!l2echo::has_valid_eth_header(1));
    CHECK(!l2echo::has_valid_eth_header(13));
    CHECK(l2echo::has_valid_eth_header(14));
    CHECK(l2echo::has_valid_eth_header(64));
    CHECK(l2echo::has_valid_eth_header(1514));
}

void test_rewrite_eth_macs_valid_frame()
{
    std::array<std::uint8_t, 18> frame = {
        0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF, // dst MAC
        0x11, 0x22, 0x33, 0x44, 0x55, 0x66, // src MAC
        0x08, 0x00,                         // EtherType (IPv4)
        0xDE, 0xAD, 0xBE, 0xEF              // payload
    };
    const std::uint8_t my_mac[l2echo::kMacAddrLen] = {
        0x02, 0x00, 0x00, 0x00, 0x00, 0x01
    };

    CHECK(l2echo::rewrite_eth_macs(frame.data(), frame.size(), my_mac));

    const std::array<std::uint8_t, 18> expected = {
        0x11, 0x22, 0x33, 0x44, 0x55, 0x66, // new dst = old src
        0x02, 0x00, 0x00, 0x00, 0x00, 0x01, // new src = my_mac
        0x08, 0x00,                         // EtherType unchanged
        0xDE, 0xAD, 0xBE, 0xEF              // payload unchanged
    };
    CHECK(frame == expected);
}

void test_rewrite_eth_macs_exact_header_size()
{
    std::array<std::uint8_t, 14> frame = {
        0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
        0x10, 0x20, 0x30, 0x40, 0x50, 0x60,
        0x08, 0x06
    };
    const std::uint8_t my_mac[l2echo::kMacAddrLen] = {
        0x00, 0x11, 0x22, 0x33, 0x44, 0x55
    };

    CHECK(l2echo::rewrite_eth_macs(frame.data(), frame.size(), my_mac));

    const std::array<std::uint8_t, 14> expected = {
        0x10, 0x20, 0x30, 0x40, 0x50, 0x60,
        0x00, 0x11, 0x22, 0x33, 0x44, 0x55,
        0x08, 0x06
    };
    CHECK(frame == expected);
}

void test_rewrite_eth_macs_short_and_null()
{
    std::array<std::uint8_t, 13> short_frame = {
        0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF,
        0x11, 0x22, 0x33, 0x44, 0x55, 0x66,
        0x08
    };
    const auto original = short_frame;
    const std::uint8_t my_mac[l2echo::kMacAddrLen] = {
        0x02, 0x00, 0x00, 0x00, 0x00, 0x01
    };

    CHECK(!l2echo::rewrite_eth_macs(short_frame.data(), short_frame.size(), my_mac));
    CHECK(short_frame == original);
    CHECK(!l2echo::rewrite_eth_macs(short_frame.data(), 0, my_mac));
    CHECK(!l2echo::rewrite_eth_macs(nullptr, 64, my_mac));
    CHECK(!l2echo::rewrite_eth_macs(short_frame.data(), 14, nullptr));
}

void test_clamp_queue_counts()
{
    const auto full = l2echo::clamp_queue_counts(4, 4, 4);
    CHECK(full.nb_rx_queues == 4);
    CHECK(full.nb_tx_queues == 4);
    CHECK(!full.clamped);

    const auto single_q = l2echo::clamp_queue_counts(4, 1, 1);
    CHECK(single_q.nb_rx_queues == 1);
    CHECK(single_q.nb_tx_queues == 1);
    CHECK(single_q.clamped);

    const auto rx_limited = l2echo::clamp_queue_counts(4, 2, 8);
    CHECK(rx_limited.nb_rx_queues == 2);
    CHECK(rx_limited.nb_tx_queues == 2);
    CHECK(rx_limited.clamped);

    const auto tx_limited = l2echo::clamp_queue_counts(4, 8, 3);
    CHECK(tx_limited.nb_rx_queues == 3);
    CHECK(tx_limited.nb_tx_queues == 3);
    CHECK(tx_limited.clamped);

    const auto zero_dev = l2echo::clamp_queue_counts(2, 0, 4);
    CHECK(zero_dev.nb_rx_queues == 0);
    CHECK(zero_dev.nb_tx_queues == 0);
    CHECK(zero_dev.clamped);

    const auto zero_req = l2echo::clamp_queue_counts(0, 4, 4);
    CHECK(zero_req.nb_rx_queues == 0);
    CHECK(zero_req.nb_tx_queues == 0);
    CHECK(!zero_req.clamped);
}

void test_mask_rss_offloads()
{
    CHECK(l2echo::mask_rss_offloads(0x7ULL, 0x5ULL) == 0x5ULL);
    CHECK(l2echo::mask_rss_offloads(0x7ULL, 0x0ULL) == 0x0ULL);
    CHECK(l2echo::mask_rss_offloads(0x5ULL, 0xFFULL) == 0x5ULL);
}

void test_lcore_queue_map()
{
    // Contiguous 0-based cores
    const auto contiguous = l2echo::LcoreQueueMap::build({0, 1, 2, 3}, 4);
    CHECK(contiguous.assigned_count() == 4);
    CHECK(contiguous.queue_for(0) == 0);
    CHECK(contiguous.queue_for(1) == 1);
    CHECK(contiguous.queue_for(2) == 2);
    CHECK(contiguous.queue_for(3) == 3);
    CHECK(!contiguous.queue_for(4).has_value());

    // Non-zero-based cores (-l 2-5)
    const auto shifted = l2echo::LcoreQueueMap::build({2, 3, 4, 5}, 4);
    CHECK(shifted.assigned_count() == 4);
    CHECK(!shifted.queue_for(0).has_value());
    CHECK(!shifted.queue_for(1).has_value());
    CHECK(shifted.queue_for(2) == 0);
    CHECK(shifted.queue_for(3) == 1);
    CHECK(shifted.queue_for(4) == 2);
    CHECK(shifted.queue_for(5) == 3);

    // Sparse core mask (-l 1,3,7)
    const auto sparse = l2echo::LcoreQueueMap::build({1, 3, 7}, 3);
    CHECK(sparse.assigned_count() == 3);
    CHECK(sparse.queue_for(1) == 0);
    CHECK(sparse.queue_for(3) == 1);
    CHECK(sparse.queue_for(7) == 2);
    CHECK(!sparse.queue_for(0).has_value());
    CHECK(!sparse.queue_for(2).has_value());

    // Clamped to fewer queues than cores
    const auto clamped = l2echo::LcoreQueueMap::build({0, 1, 2, 3}, 1);
    CHECK(clamped.assigned_count() == 1);
    CHECK(clamped.queue_for(0) == 0);
    CHECK(!clamped.queue_for(1).has_value());
    CHECK(!clamped.queue_for(2).has_value());
    CHECK(!clamped.queue_for(3).has_value());

    // Duplicate lcore IDs and zero queues
    const auto dedup = l2echo::LcoreQueueMap::build({2, 2, 5}, 4);
    CHECK(dedup.assigned_count() == 2);
    CHECK(dedup.queue_for(2) == 0);
    CHECK(dedup.queue_for(5) == 1);

    const auto none = l2echo::LcoreQueueMap::build({0, 1}, 0);
    CHECK(none.assigned_count() == 0);
    CHECK(!none.queue_for(0).has_value());
}

} // namespace

int main()
{
    test_frame_length_check();
    test_rewrite_eth_macs_valid_frame();
    test_rewrite_eth_macs_exact_header_size();
    test_rewrite_eth_macs_short_and_null();
    test_clamp_queue_counts();
    test_mask_rss_offloads();
    test_lcore_queue_map();

    if (g_failures != 0) {
        std::fprintf(stderr, "%d test check(s) failed.\n", g_failures);
        return 1;
    }

    std::printf("All l2_echo_logic unit tests passed.\n");
    return 0;
}

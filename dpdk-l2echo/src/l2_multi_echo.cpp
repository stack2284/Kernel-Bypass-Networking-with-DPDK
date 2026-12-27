/*
 * l2_multi_echo.cpp
 *
 * Multi-core DPDK Layer 2 echo server using a run-to-completion,
 * share-nothing model:
 *
 * 1. RSS: When multiple Rx queues are active and the device advertises
 *    matching RSS offloads, hardware RSS distributes incoming packets
 *    across Rx queues.
 * 2. Multi-Core: Enabled lcores (including non-zero-based or sparse masks)
 *    are mapped to dense queue IDs 0..nb_queues-1.
 * 3. Share-Nothing: Each active queue has its own dedicated Rx queue,
 *    Tx queue, and mbuf mempool.
 */

#include <inttypes.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <atomic>
#include <optional>
#include <vector>

#include <rte_eal.h>
#include <rte_errno.h>
#include <rte_ethdev.h>
#include <rte_ether.h>
#include <rte_launch.h>
#include <rte_lcore.h>
#include <rte_mbuf.h>
#include <rte_mempool.h>

#include "l2_echo_logic.hpp"

static_assert(sizeof(struct rte_ether_hdr) == l2echo::kEthHdrLen,
              "Ethernet header size mismatch");
static_assert(RTE_ETHER_ADDR_LEN == l2echo::kMacAddrLen,
              "MAC address length mismatch");

#define RX_RING_SIZE 1024
#define TX_RING_SIZE 1024
#define NUM_MBUFS 8191
#define MBUF_CACHE_SIZE 250
#define BURST_SIZE 32

static const uint16_t PORT_ID = 0;

static_assert(std::atomic<bool>::is_always_lock_free,
              "std::atomic<bool> must be lock-free for signal handler use");
static std::atomic<bool> force_quit{false};

struct LcoreContext {
    l2echo::LcoreQueueMap queue_map;
    struct rte_ether_addr my_mac;
};

static void signal_handler(int signum)
{
    if (signum == SIGINT || signum == SIGTERM) {
        force_quit.store(true, std::memory_order_relaxed);
    }
}

static int lcore_main_loop(void *arg)
{
    const auto *ctx = static_cast<const LcoreContext *>(arg);
    const unsigned int lcore_id = rte_lcore_id();
    const std::optional<std::uint16_t> maybe_queue =
        ctx->queue_map.queue_for(lcore_id);

    if (!maybe_queue.has_value()) {
        printf("Core %u has no assigned queue; exiting loop.\n", lcore_id);
        return 0;
    }

    const uint16_t queue_id = *maybe_queue;
    printf("Core %u entering main loop on queue %u.\n",
           lcore_id, (unsigned)queue_id);

    struct rte_mbuf *bufs[BURST_SIZE];

    while (!force_quit.load(std::memory_order_relaxed)) {
        const uint16_t num_rx =
            rte_eth_rx_burst(PORT_ID, queue_id, bufs, BURST_SIZE);

        if (num_rx == 0) {
            continue;
        }

        uint16_t tx_count = 0;
        for (uint16_t i = 0; i < num_rx; ++i) {
            struct rte_mbuf *buf = bufs[i];
            uint8_t *frame = rte_pktmbuf_mtod(buf, uint8_t *);

            if (!l2echo::rewrite_eth_macs(frame, rte_pktmbuf_data_len(buf),
                                          ctx->my_mac.addr_bytes)) {
                rte_pktmbuf_free(buf);
                continue;
            }
            bufs[tx_count++] = buf;
        }

        if (tx_count > 0) {
            const uint16_t num_tx =
                rte_eth_tx_burst(PORT_ID, queue_id, bufs, tx_count);
            for (uint16_t i = num_tx; i < tx_count; ++i) {
                rte_pktmbuf_free(bufs[i]);
            }
        }
    }

    printf("Core %u exiting main loop on queue %u.\n",
           lcore_id, (unsigned)queue_id);
    return 0;
}

int main(int argc, char *argv[])
{
    int ret = rte_eal_init(argc, argv);
    if (ret < 0) {
        rte_exit(EXIT_FAILURE, "EAL initialization failed: %s\n",
                 rte_strerror(rte_errno));
    }

    std::vector<std::uint32_t> enabled_lcores;
    enabled_lcores.push_back(rte_get_main_lcore());
    unsigned int lcore_id = 0;
    RTE_LCORE_FOREACH_WORKER(lcore_id) {
        enabled_lcores.push_back(lcore_id);
    }

    const uint16_t nb_lcores = static_cast<uint16_t>(enabled_lcores.size());
    printf("Running on %u lcore(s) (1 main + %u worker(s)).\n",
           (unsigned)nb_lcores, (unsigned)(nb_lcores - 1));

    if (!rte_eth_dev_is_valid_port(PORT_ID)) {
        rte_exit(EXIT_FAILURE, "Port %u is not a valid port\n",
                 (unsigned)PORT_ID);
    }

    struct rte_eth_dev_info dev_info;
    ret = rte_eth_dev_info_get(PORT_ID, &dev_info);
    if (ret < 0) {
        rte_exit(EXIT_FAILURE, "Failed to get device info for port %u: %s\n",
                 (unsigned)PORT_ID, rte_strerror(-ret));
    }

    const l2echo::QueueConfig qcfg = l2echo::clamp_queue_counts(
        nb_lcores, dev_info.max_rx_queues, dev_info.max_tx_queues);
    if (qcfg.nb_rx_queues == 0) {
        rte_exit(EXIT_FAILURE,
                 "Port %u supports 0 usable queues (max_rx=%u, max_tx=%u)\n",
                 (unsigned)PORT_ID,
                 (unsigned)dev_info.max_rx_queues,
                 (unsigned)dev_info.max_tx_queues);
    }

    if (qcfg.clamped) {
        printf("Device supports max_rx_queues=%u, max_tx_queues=%u; "
               "clamping active queues from %u to %u.\n",
               (unsigned)dev_info.max_rx_queues,
               (unsigned)dev_info.max_tx_queues,
               (unsigned)nb_lcores,
               (unsigned)qcfg.nb_rx_queues);
    }

    const uint16_t nb_rx_queues = qcfg.nb_rx_queues;
    const uint16_t nb_tx_queues = qcfg.nb_tx_queues;

    LcoreContext ctx;
    ctx.queue_map = l2echo::LcoreQueueMap::build(enabled_lcores, nb_rx_queues);

    const int dev_socket = rte_eth_dev_socket_id(PORT_ID);
    const unsigned int socket_id = (dev_socket < 0)
        ? rte_socket_id()
        : static_cast<unsigned int>(dev_socket);

    /* Configure port and mask RSS offloads against device capabilities */
    struct rte_eth_conf port_conf;
    memset(&port_conf, 0, sizeof(port_conf));

    const uint64_t desired_rss_hf =
        RTE_ETH_RSS_IP | RTE_ETH_RSS_TCP | RTE_ETH_RSS_UDP;
    const uint64_t rss_hf =
        l2echo::mask_rss_offloads(desired_rss_hf, dev_info.flow_type_rss_offloads);

    if (nb_rx_queues > 1 && rss_hf != 0) {
        port_conf.rxmode.mq_mode = RTE_ETH_MQ_RX_RSS;
        port_conf.rx_adv_conf.rss_conf.rss_hf = rss_hf;
    } else {
        port_conf.rxmode.mq_mode = RTE_ETH_MQ_RX_NONE;
        port_conf.rx_adv_conf.rss_conf.rss_hf = 0;
        if (nb_rx_queues > 1) {
            printf("Warning: device reports no matching RSS offloads; RSS disabled.\n");
        }
    }

    printf("Configuring port %u with %u Rx and %u Tx queue(s)...\n",
           (unsigned)PORT_ID, (unsigned)nb_rx_queues, (unsigned)nb_tx_queues);

    ret = rte_eth_dev_configure(PORT_ID, nb_rx_queues, nb_tx_queues, &port_conf);
    if (ret < 0) {
        rte_exit(EXIT_FAILURE, "Port configuration failed: %s\n",
                 rte_strerror(-ret));
    }

    uint16_t nb_rxd = RX_RING_SIZE;
    uint16_t nb_txd = TX_RING_SIZE;
    ret = rte_eth_dev_adjust_nb_rx_tx_desc(PORT_ID, &nb_rxd, &nb_txd);
    if (ret < 0) {
        rte_exit(EXIT_FAILURE, "Descriptor count adjustment failed: %s\n",
                 rte_strerror(-ret));
    }

    /* Create one dedicated mbuf pool per queue */
    std::vector<struct rte_mempool *> mbuf_pools(nb_rx_queues, nullptr);
    for (uint16_t queue_id = 0; queue_id < nb_rx_queues; ++queue_id) {
        char pool_name[32];
        snprintf(pool_name, sizeof(pool_name), "MBUF_POOL_%u", (unsigned)queue_id);
        mbuf_pools[queue_id] = rte_pktmbuf_pool_create(
            pool_name,
            NUM_MBUFS,
            MBUF_CACHE_SIZE,
            0,
            RTE_MBUF_DEFAULT_BUF_SIZE,
            static_cast<int>(socket_id)
        );
        if (mbuf_pools[queue_id] == NULL) {
            rte_exit(EXIT_FAILURE, "Mempool %s creation failed: %s\n",
                     pool_name, rte_strerror(rte_errno));
        }

        printf("Setting up Rx queue %u...\n", (unsigned)queue_id);
        ret = rte_eth_rx_queue_setup(
            PORT_ID,
            queue_id,
            nb_rxd,
            socket_id,
            NULL,
            mbuf_pools[queue_id]
        );
        if (ret < 0) {
            rte_exit(EXIT_FAILURE, "Rx queue %u setup failed: %s\n",
                     (unsigned)queue_id, rte_strerror(-ret));
        }

        printf("Setting up Tx queue %u...\n", (unsigned)queue_id);
        ret = rte_eth_tx_queue_setup(
            PORT_ID,
            queue_id,
            nb_txd,
            socket_id,
            NULL
        );
        if (ret < 0) {
            rte_exit(EXIT_FAILURE, "Tx queue %u setup failed: %s\n",
                     (unsigned)queue_id, rte_strerror(-ret));
        }
    }

    printf("Starting port %u...\n", (unsigned)PORT_ID);
    ret = rte_eth_dev_start(PORT_ID);
    if (ret < 0) {
        rte_exit(EXIT_FAILURE, "Port start failed: %s\n", rte_strerror(-ret));
    }

    ret = rte_eth_macaddr_get(PORT_ID, &ctx.my_mac);
    if (ret < 0) {
        rte_exit(EXIT_FAILURE, "Failed to read MAC address: %s\n",
                 rte_strerror(-ret));
    }

    printf("Port %u MAC: %02" PRIx8 ":%02" PRIx8 ":%02" PRIx8
           ":%02" PRIx8 ":%02" PRIx8 ":%02" PRIx8 "\n",
           (unsigned)PORT_ID,
           ctx.my_mac.addr_bytes[0], ctx.my_mac.addr_bytes[1],
           ctx.my_mac.addr_bytes[2], ctx.my_mac.addr_bytes[3],
           ctx.my_mac.addr_bytes[4], ctx.my_mac.addr_bytes[5]);

    ret = rte_eth_promiscuous_enable(PORT_ID);
    if (ret < 0) {
        fprintf(stderr, "Warning: failed to enable promiscuous mode: %s\n",
                rte_strerror(-ret));
    } else {
        printf("Promiscuous mode enabled.\n");
    }

    signal(SIGINT, signal_handler);
    signal(SIGTERM, signal_handler);

    printf("\nLaunching main loop on %u lcore(s) (%u active queue(s)). "
           "Press Ctrl+C to quit.\n",
           (unsigned)nb_lcores, (unsigned)ctx.queue_map.assigned_count());

    /* CALL_MAIN runs lcore_main_loop on all workers and the main lcore */
    rte_eal_mp_remote_launch(lcore_main_loop, &ctx, CALL_MAIN);
    rte_eal_mp_wait_lcore();

    printf("\nStopping port %u...\n", (unsigned)PORT_ID);
    ret = rte_eth_dev_stop(PORT_ID);
    if (ret != 0) {
        fprintf(stderr, "Port stop failed: %s\n", rte_strerror(-ret));
    }
    ret = rte_eth_dev_close(PORT_ID);
    if (ret != 0) {
        fprintf(stderr, "Port close failed: %s\n", rte_strerror(-ret));
    }
    rte_eal_cleanup();
    return 0;
}

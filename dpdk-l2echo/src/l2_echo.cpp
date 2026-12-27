// l2_echo.cpp
#include <inttypes.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* DPDK headers */
#include <rte_eal.h>
#include <rte_errno.h>
#include <rte_ethdev.h>
#include <rte_ether.h>
#include <rte_lcore.h>
#include <rte_mbuf.h>

#include "l2_echo_logic.hpp"

static_assert(sizeof(struct rte_ether_hdr) == l2echo::kEthHdrLen,
              "Ethernet header size mismatch");
static_assert(RTE_ETHER_ADDR_LEN == l2echo::kMacAddrLen,
              "MAC address length mismatch");

/* --- Configuration Constants --- */
#define RX_RING_SIZE 1024
#define TX_RING_SIZE 1024
#define NUM_MBUFS 8191
#define MBUF_CACHE_SIZE 250
#define BURST_SIZE 32

/* port id */
static const uint16_t PORT_ID = 0;

static volatile sig_atomic_t force_quit = 0;

static void signal_handler(int signum)
{
    if (signum == SIGINT || signum == SIGTERM) {
        force_quit = 1;
    }
}

int main(int argc, char *argv[])
{
    int ret;

    /* 1) Initialize EAL */
    ret = rte_eal_init(argc, argv);
    if (ret < 0) {
        rte_exit(EXIT_FAILURE, "EAL initialization failed: %s\n",
                 rte_strerror(rte_errno));
    }

    /* 2) Check port and device capabilities */
    if (!rte_eth_dev_is_valid_port(PORT_ID)) {
        rte_exit(EXIT_FAILURE, "Port %u isn't a valid port\n", (unsigned)PORT_ID);
    }

    struct rte_eth_dev_info dev_info;
    ret = rte_eth_dev_info_get(PORT_ID, &dev_info);
    if (ret < 0) {
        rte_exit(EXIT_FAILURE, "Failed to get device info for port %u: %s\n",
                 (unsigned)PORT_ID, rte_strerror(-ret));
    }

    const l2echo::QueueConfig qcfg = l2echo::clamp_queue_counts(
        1, dev_info.max_rx_queues, dev_info.max_tx_queues);
    if (qcfg.nb_rx_queues == 0) {
        rte_exit(EXIT_FAILURE,
                 "Port %u does not support at least 1 Rx and 1 Tx queue "
                 "(max_rx=%u, max_tx=%u)\n",
                 (unsigned)PORT_ID,
                 (unsigned)dev_info.max_rx_queues,
                 (unsigned)dev_info.max_tx_queues);
    }

    const int dev_socket = rte_eth_dev_socket_id(PORT_ID);
    const unsigned int socket_id = (dev_socket < 0)
        ? rte_socket_id()
        : static_cast<unsigned int>(dev_socket);

    /* 3) Create mbuf pool */
    struct rte_mempool *mbuf_pool = rte_pktmbuf_pool_create(
        "MBUF_POOL",
        NUM_MBUFS,
        MBUF_CACHE_SIZE,
        0,
        RTE_MBUF_DEFAULT_BUF_SIZE,
        static_cast<int>(socket_id)
    );
    if (mbuf_pool == NULL) {
        rte_exit(EXIT_FAILURE, "Mempool creation failed: %s\n",
                 rte_strerror(rte_errno));
    }

    /* 4) Configure port */
    struct rte_eth_conf port_conf;
    memset(&port_conf, 0, sizeof(port_conf));

    ret = rte_eth_dev_configure(PORT_ID, qcfg.nb_rx_queues, qcfg.nb_tx_queues,
                                &port_conf);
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

    /* 5) Setup Rx queue */
    ret = rte_eth_rx_queue_setup(
        PORT_ID, 0, nb_rxd,
        socket_id,
        NULL,
        mbuf_pool
    );
    if (ret < 0) {
        rte_exit(EXIT_FAILURE, "Rx queue setup failed: %s\n",
                 rte_strerror(-ret));
    }

    /* 6) Setup Tx queue */
    ret = rte_eth_tx_queue_setup(
        PORT_ID, 0, nb_txd,
        socket_id,
        NULL
    );
    if (ret < 0) {
        rte_exit(EXIT_FAILURE, "Tx queue setup failed: %s\n",
                 rte_strerror(-ret));
    }

    /* 7) Start port */
    ret = rte_eth_dev_start(PORT_ID);
    if (ret < 0) {
        rte_exit(EXIT_FAILURE, "Port start failed: %s\n",
                 rte_strerror(-ret));
    }

    /* 8) Get MAC address */
    struct rte_ether_addr my_mac;
    ret = rte_eth_macaddr_get(PORT_ID, &my_mac);
    if (ret < 0) {
        rte_exit(EXIT_FAILURE, "Failed to read MAC address: %s\n",
                 rte_strerror(-ret));
    }

    printf("Port %u MAC: %02" PRIx8 ":%02" PRIx8 ":%02" PRIx8
           ":%02" PRIx8 ":%02" PRIx8 ":%02" PRIx8 "\n",
           (unsigned)PORT_ID,
           my_mac.addr_bytes[0], my_mac.addr_bytes[1],
           my_mac.addr_bytes[2], my_mac.addr_bytes[3],
           my_mac.addr_bytes[4], my_mac.addr_bytes[5]);

    ret = rte_eth_promiscuous_enable(PORT_ID);
    if (ret < 0) {
        fprintf(stderr, "Warning: failed to enable promiscuous mode: %s\n",
                rte_strerror(-ret));
    } else {
        printf("Promiscuous mode enabled.\n");
    }

    signal(SIGINT, signal_handler);
    signal(SIGTERM, signal_handler);

    printf("\nCore %u is entering the main processing loop. Press Ctrl+C to quit.\n",
           (unsigned)rte_lcore_id());

    /* 9) Main packet loop */
    while (!force_quit) {
        struct rte_mbuf *bufs[BURST_SIZE];
        const uint16_t num_rx = rte_eth_rx_burst(PORT_ID, 0, bufs, BURST_SIZE);

        if (num_rx == 0) {
            continue;
        }

        uint16_t tx_count = 0;
        for (uint16_t i = 0; i < num_rx; ++i) {
            struct rte_mbuf *buf = bufs[i];
            uint8_t *frame = rte_pktmbuf_mtod(buf, uint8_t *);

            if (!l2echo::rewrite_eth_macs(frame, rte_pktmbuf_data_len(buf),
                                          my_mac.addr_bytes)) {
                rte_pktmbuf_free(buf);
                continue;
            }
            bufs[tx_count++] = buf;
        }

        if (tx_count > 0) {
            const uint16_t num_tx = rte_eth_tx_burst(PORT_ID, 0, bufs, tx_count);
            for (uint16_t i = num_tx; i < tx_count; ++i) {
                rte_pktmbuf_free(bufs[i]);
            }
        }
    }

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

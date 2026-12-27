# DPDK Layer-2 Echo Servers (`dpdk-l2echo`)

Two C++17 DPDK Layer-2 Ethernet echo applications for Linux, a DPDK-free header containing the shared packet/queue logic, an offline unit test binary, and shell scripts for Ubuntu environment setup.

> **Verification status:** The shared packet and queue logic is verified by offline unit tests. The workflow in `.github/workflows/ci.yml` is set up to compile both DPDK applications on Ubuntu against `libdpdk-dev`; the current version has not been compiled or run against DPDK on the development Mac. No throughput, latency, or multi-core scaling numbers have been measured.

---

## What It Is

- **`l2_echo`** (`dpdk-l2echo/src/l2_echo.cpp`) — Single-core L2 echo server on DPDK port `0` with one Rx queue, one Tx queue, and one mbuf mempool.
- **`l2_multi_echo`** (`dpdk-l2echo/src/l2_multi_echo.cpp`) — Multi-core L2 echo server on DPDK port `0` that clamps Rx/Tx queue counts to the NIC's reported limits, creates one mbuf mempool per queue, maps enabled lcores to dense queue IDs `0..nb_queues-1`, and enables hardware RSS when multiple queues and matching RSS offloads are available.
- **`l2_echo_logic.hpp`** (`dpdk-l2echo/src/l2_echo_logic.hpp`) — Pure C++17 header (no DPDK dependency) implementing Ethernet header length checks, in-place MAC rewriting, queue count clamping, RSS offload masking, and lcore-to-queue mapping.

---

## How It Works

1. **Initialization & device checks:** Both apps initialize DPDK EAL, verify port `0` is valid, and call `rte_eth_dev_info_get()` to inspect `max_rx_queues`, `max_tx_queues`, and (in `l2_multi_echo`) `flow_type_rss_offloads`. Descriptor ring sizes (`1024` Rx / `1024` Tx) are adjusted via `rte_eth_dev_adjust_nb_rx_tx_desc()`.
2. **Queue & RSS setup (`l2_multi_echo`):** Queue count is clamped to `min(nb_lcores, max_rx_queues, max_tx_queues)`. Enabled lcores (including non-zero-based or sparse lists like `-l 2-5` or `-l 1,3`) are mapped densely to `0..nb_queues-1`; any excess lcores beyond `nb_queues` exit their worker loop immediately without polling a queue. When `nb_rx_queues > 1`, desired RSS flags (`IP | TCP | UDP`) are masked with `dev_info.flow_type_rss_offloads`; if none match or only 1 queue is active, RSS is disabled (`RTE_ETH_MQ_RX_NONE`). Each active queue gets its own `MBUF_POOL_<q>` mempool (`8191` mbufs, cache `250`).
3. **Packet processing loop:** Each active lcore polls `rte_eth_rx_burst()` in bursts of `32` mbufs and passes each frame's first segment (`rte_pktmbuf_data_len(buf)`) to `l2echo::rewrite_eth_macs()`:
   - Frames shorter than `14` bytes are freed and dropped.
   - Valid frames have bytes `6..11` (original source MAC) copied to bytes `0..5` (destination MAC), and port `0`'s MAC written into bytes `6..11` (source MAC). Bytes `12..13` (EtherType) and the payload are left untouched.
   - Valid frames are sent via `rte_eth_tx_burst()`; any unsent mbufs are freed.
4. **Shutdown:** Both apps install `SIGINT`/`SIGTERM` handlers that set a stop flag. On exit, `l2_multi_echo` waits for worker lcores via `rte_eal_mp_wait_lcore()`, and both apps call `rte_eth_dev_stop()`, `rte_eth_dev_close()`, and `rte_eal_cleanup()`.

---

## Setup (Linux / Ubuntu)

### 1. Install DPDK

**Option A — Ubuntu packages:**

```bash
sudo apt-get update
sudo apt-get install -y g++ libdpdk-dev pkg-config dpdk
```

(`dpdk` provides `dpdk-devbind.py` for step 2; building only, as in CI, needs `g++ libdpdk-dev pkg-config`.)

**Option B — Build DPDK 24.03 from source:**

```bash
chmod +x dpdk-l2echo/setup.sh
sudo ./dpdk-l2echo/setup.sh
```

Set `DPDK_SHA256=<expected-sha256>` (with `sudo -E`) to verify the downloaded tarball checksum before extraction. Re-running `setup.sh` when `build/` already exists reconfigures Meson cleanly.

### 2. Configure Hugepages and Bind a NIC (per reboot)

> Run these from a local or VM console, not over SSH, if you are binding your primary NIC. Binding moves the NIC away from the Linux kernel and drops active network/SSH connections on that interface.

```bash
# Allocate 2 MiB hugepages and mount hugetlbfs at /mnt/huge
sudo ./dpdk-l2echo/scripts/setup_env.sh

# Bind a NIC to a DPDK user-space driver
sudo ./dpdk-l2echo/scripts/bind_nic.sh
```

Environment overrides supported by the scripts:

- `setup_env.sh`: `NUM_HUGEPAGES` (default `1024`), `HUGE_MOUNT` (default `/mnt/huge`), `NUMA_NODE` (default `0`; falls back to `/sys/kernel/mm/hugepages` on non-NUMA systems). Verifies the actual allocated count before succeeding.
- `bind_nic.sh`: `DPDK_DEVBIND` (auto-discovered via `PATH` and `/usr/{local/,}{bin,sbin}/dpdk-devbind.py`), `DPDK_DRIVER` (default `uio_pci_generic`; e.g. `vfio-pci`), `KERNEL_DRIVER` (default `virtio-pci`), `NIC_IF_NAME`, and `NIC_PCI_ADDR`. Exits non-zero if `dpdk-devbind.py` or a matching NIC is not found.

---

## Build and Run

```bash
# Build both DPDK applications into dpdk-l2echo/build/
make -C dpdk-l2echo

# Single-core echo server
sudo ./dpdk-l2echo/build/l2_echo -l 1

# Multi-core echo server (contiguous, shifted, or sparse lcore lists supported)
sudo ./dpdk-l2echo/build/l2_multi_echo -l 0-3
# Examples:
# sudo ./dpdk-l2echo/build/l2_multi_echo -l 2-5
# sudo ./dpdk-l2echo/build/l2_multi_echo -l 1,3
```

Press `Ctrl+C` (`SIGINT`) or send `SIGTERM` for a clean shutdown.

---

## Test

### Offline Unit Tests (no DPDK required)

```bash
make -C dpdk-l2echo test
```

Builds and runs `dpdk-l2echo/tests/test_l2_echo_logic.cpp` into `dpdk-l2echo/build/test_l2_echo_logic` without invoking `pkg-config` or linking DPDK. It checks:

- Ethernet header minimum length validation (`< 14` vs `>= 14` bytes).
- In-place MAC rewrite on exact 14-byte and payload-bearing frames, plus rejection/non-modification of short or null buffers.
- Symmetric queue clamping against `max_rx_queues` and `max_tx_queues`.
- RSS offload masking.
- Dense lcore-to-queue mapping for contiguous, non-zero-based, sparse, clamped, and duplicate lcore lists.

### Continuous Integration

`.github/workflows/ci.yml` runs on `ubuntu-latest`:

1. Checks shell script syntax (`bash -n`).
2. Runs `make -C dpdk-l2echo test` before installing DPDK.
3. Installs `g++`, `libdpdk-dev`, and `pkg-config`.
4. Compiles both `l2_echo` and `l2_multi_echo` via `make -B -C dpdk-l2echo all`.

### Note on Live Packet Verification

Pinging the VM's IP and observing 100% packet loss only confirms the kernel no longer owns the NIC. To confirm Layer-2 echoing on a live NIC, send Ethernet frames from a peer host and capture the returning frames with `tcpdump` to verify swapped source/destination MAC addresses.

---

## Project Layout

```text
.
├── .github/workflows/ci.yml              # Ubuntu CI: shell syntax, offline tests, DPDK build
├── .gitignore                            # Ignores .DS_Store, build/, *.o, *.d
├── LICENSE                               # MIT License
├── readme.md                             # Project documentation (this file)
├── README_fixed.md                       # Legacy README copy (kept untouched)
└── dpdk-l2echo/
    ├── Makefile                          # Builds l2_echo, l2_multi_echo, and offline unit tests
    ├── setup.sh                          # Installs build deps and builds DPDK 24.03 on Ubuntu
    ├── scripts/
    │   ├── setup_env.sh                  # Mounts hugetlbfs and allocates/verifies 2 MiB hugepages
    │   └── bind_nic.sh                   # Locates dpdk-devbind.py and binds a NIC to DPDK driver
    ├── src/
    │   ├── l2_echo_logic.hpp             # DPDK-free C++17 packet/queue/RSS helper logic
    │   ├── l2_echo.cpp                   # Single-core DPDK L2 echo app
    │   └── l2_multi_echo.cpp             # Multi-core RSS DPDK L2 echo app
    └── tests/
        └── test_l2_echo_logic.cpp        # Plain C++17 unit tests for l2_echo_logic.hpp
```

---

## Known Limits

- **Not measured or run on hardware:** the current version has not been run on a DPDK-capable machine; no latency, throughput, or multi-core scaling benchmarks exist.
- **Single port:** Hardcoded to `PORT_ID = 0`.
- **Pure L2 rewrite on first segment only:** Checks `rte_pktmbuf_data_len(buf) >= 14` and rewrites only the 14-byte Ethernet II header; does not parse VLAN tags, IP/ICMP headers, or checksums, and does not linearize multi-segment headers.
- **No runtime stats:** Neither app maintains per-core packet/drop counters.
- **Single-queue virtual NICs:** Environments that expose only one queue (such as UTM's Apple Virtualization backend) clamp `l2_multi_echo` to 1 queue with RSS disabled; multi-queue RSS requires a multi-queue NIC or hypervisor configuration (e.g., QEMU/KVM `virtio-net-pci,mq=on` or a multi-queue physical NIC).
- **No live DPDK packet-loopback CI test yet:** CI verifies compilation against `libdpdk-dev` and runs the offline C++17 unit tests, not a live `net_ring`/veth packet run.

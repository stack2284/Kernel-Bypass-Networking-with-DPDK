#!/bin/bash
# Configures hugetlbfs and allocates 2 MiB hugepages for DPDK.
# Must be run as root (or with sudo).
#
# Optional environment overrides:
#   NUM_HUGEPAGES (default: 1024)
#   HUGE_MOUNT    (default: /mnt/huge)
#   NUMA_NODE     (default: 0)

set -euo pipefail

if [ "$(id -u)" -ne 0 ]; then
    echo "This script must be run as root (e.g. with sudo)." >&2
    exit 1
fi

NUM_HUGEPAGES="${NUM_HUGEPAGES:-1024}"
HUGE_MOUNT="${HUGE_MOUNT:-/mnt/huge}"
NUMA_NODE="${NUMA_NODE:-0}"

NODE_HUGEPAGES="/sys/devices/system/node/node${NUMA_NODE}/hugepages/hugepages-2048kB/nr_hugepages"
GLOBAL_HUGEPAGES="/sys/kernel/mm/hugepages/hugepages-2048kB/nr_hugepages"

if [ -w "$NODE_HUGEPAGES" ]; then
    HUGEPAGES_FILE="$NODE_HUGEPAGES"
elif [ -w "$GLOBAL_HUGEPAGES" ]; then
    HUGEPAGES_FILE="$GLOBAL_HUGEPAGES"
else
    echo "Error: no writable 2048kB hugepages sysfs path found." >&2
    exit 1
fi

echo "--- Mounting hugetlbfs at ${HUGE_MOUNT} ---"
if mountpoint -q "$HUGE_MOUNT"; then
    umount "$HUGE_MOUNT"
fi
mkdir -p "$HUGE_MOUNT"
mount -t hugetlbfs nodev "$HUGE_MOUNT"

echo "--- Allocating ${NUM_HUGEPAGES} x 2 MiB hugepages via ${HUGEPAGES_FILE} ---"
echo "$NUM_HUGEPAGES" > "$HUGEPAGES_FILE"

ACTUAL_HUGEPAGES=$(cat "$HUGEPAGES_FILE")
if [ "$ACTUAL_HUGEPAGES" -lt "$NUM_HUGEPAGES" ]; then
    echo "Error: requested ${NUM_HUGEPAGES} hugepages, but only ${ACTUAL_HUGEPAGES} were allocated." >&2
    exit 1
fi

echo "--- Hugepage allocation complete (${ACTUAL_HUGEPAGES} pages) ---"
grep -i HugePages /proc/meminfo || true

#!/bin/bash
# Finds a kernel-bound NIC (or uses explicit PCI/interface overrides) and
# binds it to a DPDK-compatible user-space driver.
# Must be run as root (or with sudo) from a local/VM console (drops SSH on primary NIC).
#
# Optional environment overrides:
#   DPDK_DEVBIND  - explicit path to dpdk-devbind.py
#   DPDK_DRIVER   - user-space driver to bind (default: uio_pci_generic; e.g. vfio-pci)
#   KERNEL_DRIVER - kernel driver filter for auto-detection (default: virtio-pci)
#   NIC_IF_NAME   - specific Linux interface name to bind (e.g. enp0s1)
#   NIC_PCI_ADDR  - specific PCI address to bind (e.g. 0000:00:01.0)

set -euo pipefail

if [ "$(id -u)" -ne 0 ]; then
    echo "This script must be run as root (e.g. with sudo)." >&2
    exit 1
fi

DPDK_DRIVER="${DPDK_DRIVER:-uio_pci_generic}"
KERNEL_DRIVER="${KERNEL_DRIVER:-virtio-pci}"
NIC_PCI_ADDR="${NIC_PCI_ADDR:-}"
NIC_IF_NAME="${NIC_IF_NAME:-}"

find_devbind() {
    if [ -n "${DPDK_DEVBIND:-}" ]; then
        if [ -x "$DPDK_DEVBIND" ]; then
            echo "$DPDK_DEVBIND"
            return 0
        fi
        echo "Error: DPDK_DEVBIND is not executable: ${DPDK_DEVBIND}" >&2
        return 1
    fi
    if command -v dpdk-devbind.py >/dev/null 2>&1; then
        command -v dpdk-devbind.py
        return 0
    fi
    for candidate in \
        /usr/local/bin/dpdk-devbind.py \
        /usr/local/sbin/dpdk-devbind.py \
        /usr/bin/dpdk-devbind.py \
        /usr/sbin/dpdk-devbind.py; do
        if [ -x "$candidate" ]; then
            echo "$candidate"
            return 0
        fi
    done
    return 1
}

if ! DEV_BIND_SCRIPT=$(find_devbind); then
    echo "Error: dpdk-devbind.py not found in PATH or standard locations." >&2
    echo "Install dpdk-devbind.py or set DPDK_DEVBIND=/path/to/dpdk-devbind.py." >&2
    exit 1
fi

echo "--- Querying network devices via ${DEV_BIND_SCRIPT} ---"
STATUS_OUTPUT=$("$DEV_BIND_SCRIPT" --status-dev net)

if [ -z "$NIC_PCI_ADDR" ]; then
    if [ -n "$NIC_IF_NAME" ]; then
        MATCH_LINE=$(awk -v target="if=${NIC_IF_NAME}" '{for (i = 1; i <= NF; i++) if ($i == target) { print; exit }}' <<< "$STATUS_OUTPUT")
    else
        MATCH_LINE=$(awk -v target="drv=${KERNEL_DRIVER}" '{for (i = 1; i <= NF; i++) if ($i == target) { print; exit }}' <<< "$STATUS_OUTPUT")
    fi

    if [ -n "$MATCH_LINE" ]; then
        NIC_PCI_ADDR=$(printf '%s\n' "$MATCH_LINE" | awk '{print $1}')
        if [ -z "$NIC_IF_NAME" ]; then
            NIC_IF_NAME=$(printf '%s\n' "$MATCH_LINE" | grep -o 'if=[^ ]*' | cut -d'=' -f2 || true)
        fi
    fi
elif [ -z "$NIC_IF_NAME" ]; then
    MATCH_LINE=$(printf '%s\n' "$STATUS_OUTPUT" | grep -m 1 -F "$NIC_PCI_ADDR" || true)
    if [ -n "$MATCH_LINE" ]; then
        NIC_IF_NAME=$(printf '%s\n' "$MATCH_LINE" | grep -o 'if=[^ ]*' | cut -d'=' -f2 || true)
    fi
fi

if [ -z "$NIC_PCI_ADDR" ]; then
    echo "Error: no matching kernel-bound NIC found (KERNEL_DRIVER=${KERNEL_DRIVER}, NIC_IF_NAME=${NIC_IF_NAME:-<auto>})." >&2
    printf '%s\n' "$STATUS_OUTPUT" >&2
    exit 1
fi

echo "Selected NIC: PCI=${NIC_PCI_ADDR} interface=${NIC_IF_NAME:-<none>}"

echo "--- Loading kernel module ${DPDK_DRIVER} ---"
modprobe "$DPDK_DRIVER"

if [ -n "$NIC_IF_NAME" ]; then
    echo "--- Taking interface ${NIC_IF_NAME} down ---"
    ip link set dev "$NIC_IF_NAME" down
fi

echo "--- Binding ${NIC_PCI_ADDR} to ${DPDK_DRIVER} ---"
"$DEV_BIND_SCRIPT" --bind="$DPDK_DRIVER" "$NIC_PCI_ADDR"

echo "--- Bind complete. Final status: ---"
"$DEV_BIND_SCRIPT" --status-dev net

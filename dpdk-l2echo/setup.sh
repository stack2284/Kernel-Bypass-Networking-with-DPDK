#!/bin/bash
#
# Sets up a DPDK 24.03 build environment on Ubuntu 24.04 (or similar Debian-based Linux).
#
# 1. Installs build tools, kernel extra modules, and DPDK dependencies.
# 2. Downloads, compiles, and installs DPDK from source.
#
# USAGE:
#   chmod +x setup.sh
#   sudo ./setup.sh
# Optional:
#   DPDK_SHA256=<expected-sha256> sudo -E ./setup.sh

set -euo pipefail

# --- 0. Root Check ---
if [ "$(id -u)" -ne 0 ]; then
    echo "This script must be run as root (e.g. with sudo)." >&2
    echo "Please run: sudo $0" >&2
    exit 1
fi

# --- Configuration ---
DPDK_VERSION="${DPDK_VERSION:-dpdk-24.03}"
TARBALL="${DPDK_VERSION}.tar.xz"
DOWNLOAD_URL="https://fast.dpdk.org/rel/${TARBALL}"

run_as_user() {
    if [ -n "${SUDO_USER:-}" ]; then
        sudo -u "$SUDO_USER" -- "$@"
    else
        "$@"
    fi
}

# Find the invoking user's home directory, handling empty SUDO_USER cleanly
if [ -n "${SUDO_USER:-}" ]; then
    USER_HOME=$(getent passwd "$SUDO_USER" | cut -d: -f6)
else
    USER_HOME="${HOME:-/root}"
fi

if [ -z "$USER_HOME" ] || [ ! -d "$USER_HOME" ]; then
    echo "Error: could not determine target home directory." >&2
    exit 1
fi

DPDK_SRC_DIR="${USER_HOME}/${DPDK_VERSION}"

echo "--- Setting up Ubuntu host/VM for DPDK ---"
echo "DPDK source directory: ${DPDK_SRC_DIR}"

# --- 1. Install Dependencies ---
echo ""
echo "Updating apt and installing dependencies..."
apt-get update
apt-get install -y build-essential meson ninja-build python3-pyelftools \
                   libnuma-dev pkg-config "linux-modules-extra-$(uname -r)" wget

# --- 2. Download DPDK ---
echo ""
echo "Downloading DPDK to ${USER_HOME}..."
cd "$USER_HOME"
if [ ! -f "$TARBALL" ]; then
    run_as_user wget "$DOWNLOAD_URL"
else
    echo "DPDK tarball already downloaded: ${TARBALL}"
fi

if [ -n "${DPDK_SHA256:-}" ]; then
    echo "Verifying SHA-256 checksum of ${TARBALL}..."
    printf '%s  %s\n' "$DPDK_SHA256" "$TARBALL" | sha256sum -c -
else
    echo "Note: DPDK_SHA256 not set; skipping tarball checksum verification."
fi

# --- 3. Extract DPDK ---
if [ -d "$DPDK_SRC_DIR" ]; then
    echo "DPDK directory already exists, skipping extraction."
else
    echo "Extracting ${TARBALL}..."
    run_as_user tar -xf "$TARBALL"
fi

# --- 4. Build and Install DPDK ---
echo ""
echo "Building DPDK..."
cd "$DPDK_SRC_DIR"
if [ -f "build/build.ninja" ]; then
    echo "Existing build directory found; reconfiguring with meson..."
    run_as_user meson setup --reconfigure build -Dplatform=generic
else
    run_as_user meson setup build -Dplatform=generic
fi
run_as_user ninja -C build

echo "Installing DPDK..."
ninja -C build install
ldconfig

echo ""
echo "--------------------------------------------------------"
echo "DPDK environment is set up."
echo ""
echo "How to run after each reboot (from the VM/host console, not SSH):"
echo "  1. cd <repo>/dpdk-l2echo"
echo "  2. sudo ./scripts/setup_env.sh"
echo "  3. sudo ./scripts/bind_nic.sh"
echo "  4. make"
echo "  5. sudo ./build/l2_echo -l 1"
echo "     (or sudo ./build/l2_multi_echo -l 0-3)"
echo "--------------------------------------------------------"

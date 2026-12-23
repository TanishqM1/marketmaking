#!/usr/bin/env bash
# One-time setup for Ubuntu 24.04: the Lima VM on the Mac, and native Linux on the PC.
# Safe to re-run. Usage: scripts/setup_ubuntu.sh
set -euo pipefail

if [[ $EUID -ne 0 ]]; then
    exec sudo "$0" "$@"
fi

TARGET_USER=${SUDO_USER:-$USER}
HUGEPAGES_1GB=${HUGEPAGES_1GB:-2}

apt-get update
DEBIAN_FRONTEND=noninteractive apt-get install -y \
    build-essential g++-14 clang clangd clang-format clang-tidy lld \
    cmake ninja-build ccache gdb pkg-config git \
    libgtest-dev libgmock-dev libbenchmark-dev \
    libnuma-dev numactl \
    libbpf-dev libxdp-dev xdp-tools \
    linux-tools-common linux-tools-generic "linux-tools-$(uname -r)" \
    iproute2 ethtool tcpdump netcat-openbsd socat \
    python3 python3-venv python3-pip

cat > /etc/sysctl.d/90-mm.conf <<EOF
kernel.perf_event_paranoid = 1
kernel.kptr_restrict = 0
net.core.rmem_max = 33554432
net.core.wmem_max = 33554432
# memory compaction never moves locked (mlockall) pages: a moved page faults on its next touch.
vm.compact_unevictable_allowed = 0
# ThreadSanitizer aborts with more address randomization than this (the default is 32 / 33).
vm.mmap_rnd_bits = 28
EOF
sysctl --system > /dev/null

cat > /etc/security/limits.d/90-mm.conf <<EOF
${TARGET_USER} - memlock unlimited
EOF

cat > /etc/default/grub.d/90-mm.cfg <<EOF
GRUB_CMDLINE_LINUX_DEFAULT="\$GRUB_CMDLINE_LINUX_DEFAULT hugepagesz=1G hugepages=${HUGEPAGES_1GB}"
EOF
update-grub > /dev/null 2>&1

echo
echo "g++      $(g++-14 --version | head -1)"
echo "clang++  $(clang++ --version | head -1)"
echo "cmake    $(cmake --version | head -1)"
echo "perf     $(perf --version 2>&1 | head -1)"
echo "kernel   $(uname -r)"
echo "1G pages now: $(cat /sys/kernel/mm/hugepages/hugepages-1048576kB/nr_hugepages) (want ${HUGEPAGES_1GB} after reboot)"
echo "memlock limit applies on next login; 1G hugepages apply after reboot"

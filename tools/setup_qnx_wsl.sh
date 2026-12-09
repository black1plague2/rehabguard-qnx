#!/bin/bash
# One-time setup of QNX SDP 8.0 + the QEMU quick start target inside Ubuntu (native or WSL2).
# Based on QNX's guide "Using QNX SDP 8.0 with WSL2 on Windows".
#
# Before running: you need a myQNX account, the free QNX Everywhere licence key,
# and the "QNX Software Center for Linux hosts" installer (qnx-setup-*-linux.run).
# Your password is read with `read -s` and passed only to the QNX installer; it is never stored.
# (Like QNX's own guide, it is passed as a command-line argument, which other local users could see
#  in the process list while it runs. Fine on a personal WSL; do not run this on a shared machine.)
set -euo pipefail

say() { printf '\n\033[1;32m==> %s\033[0m\n' "$*"; }

say "1/6 Host packages (QEMU, Java for the Software Center)"
sudo apt-get update -qq
sudo apt-get install -y qemu-system-x86 bridge-utils net-tools make gcc python3 default-jre >/dev/null
sudo usermod -aG kvm "$USER" || true
if [ -e /dev/kvm ]; then echo "KVM available: QEMU will be fast."; else echo "No /dev/kvm: QEMU will run in software emulation (slower but works)."; fi

say "2/6 QNX Software Center"
QSC="$HOME/qnx/qnxsoftwarecenter/qnxsoftwarecenter_clt"
if [ ! -x "$QSC" ]; then
    RUN=$(ls /mnt/c/Users/*/Downloads/qnx-setup-*-linux.run 2>/dev/null | head -1 || true)
    [ -n "$RUN" ] || { echo "Put qnx-setup-*-linux.run in your Windows Downloads folder and run again."; exit 1; }
    cp "$RUN" /tmp/qnx-setup.run && chmod +x /tmp/qnx-setup.run
    # The installer shows the QNX licence terms; read and accept them yourself.
    /tmp/qnx-setup.run
fi

say "3/6 myQNX sign-in (typed here only, not saved)"
read -rp  "myQNX email: " QNX_USER
read -rsp "myQNX password: " QNX_PASS; echo
read -rp  "QNX Everywhere licence key (leave empty if already added): " QNX_KEY

if [ -n "$QNX_KEY" ]; then
    "$QSC" -myqnx.user "$QNX_USER" -myqnx.password "$QNX_PASS" -addLicenseKey "$QNX_KEY"
fi

say "4/6 Install QNX SDP 8.0 into ~/qnx800 (several GB, be patient)"
if [ ! -f "$HOME/qnx800/qnxsdp-env.sh" ]; then
    "$QSC" -myqnx.user "$QNX_USER" -myqnx.password "$QNX_PASS" \
        -cleanInstall -mirrorBaseline qnx800 -installBaseline com.qnx.qnx800 -destination "$HOME/qnx800"
fi

say "5/6 QEMU quick start image"
if [ ! -d "$HOME/qnx800/images/qemu" ]; then
    # If this flag is not accepted by your QSC version, install "QNX SDP 8.0 Quick Start Target Image for QEMU"
    # from the Software Center GUI (Manage Installation > Available > search "quick start").
    "$QSC" -myqnx.user "$QNX_USER" -myqnx.password "$QNX_PASS" \
        -installPackage com.qnx.qnx800.quickstart.qemu -destination "$HOME/qnx800" || \
        echo "Could not install the QEMU image from the command line; use the GUI as noted above."
fi
unset QNX_PASS

say "6/6 Check the toolchain"
# shellcheck disable=SC1091
source "$HOME/qnx800/qnxsdp-env.sh"
qcc -V 2>&1 | head -5 || true
cd "$(dirname "$0")/.." && make && file build/x86_64/rg-* || true

cat <<'EOF'

Done. Next:
  source ~/qnx800/qnxsdp-env.sh
  cd ~/qnx800/images/qemu && ./unpack_qemu_image.sh && cd qemu
  mkqnximage --run=-h        # boot the QNX 8.0 target (headless)
  mkqnximage --getip         # its IP address
  qnx/deploy.sh <ip>         # from the rehabguard folder
EOF

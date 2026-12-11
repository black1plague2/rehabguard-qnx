# Build and run on QNX 8.0

Status, 11 Dec: every step below has been run on QNX 8.0 (SDP 8.0, qcc 12.2.0, QEMU x86_64). Raw output: [docs/evidence](evidence/).

| | |
|---|---|
| QNX version | QNX SDP 8.0 (free noncommercial licence, "QNX Everywhere") |
| Target | QNX 8.0 x86_64 in QEMU (official quick start image). Other architectures are not tried. |
| Toolchain | `qcc -Vgcc_ntox86_64` (based on GCC, from SDP 8.0) |
| Host | Ubuntu 24.04 (native or WSL2 on Windows 11). Python 3.10+ for the dashboard. |

## 1. Get QNX SDP 8.0 (once)

1. Create a myQNX account and get the free licence: https://qnx.com/getqnx (the key can take up to an hour to appear).
2. On Windows, install WSL2 Ubuntu 24.04 (`wsl --install -d Ubuntu-24.04`). Inside it, check `ls /dev/kvm` (QEMU is much faster with KVM).
3. Install QNX Software Center for Linux, then SDP 8.0 and the QEMU quick start image `com.qnx.qnx800.quickstart.qemu`. QNX's own guide: https://qnx.software/en/blog/2026/using-qnx-sdp-with-wsl2-on-windows
4. `source ~/qnx800/qnxsdp-env.sh` in every new shell. `qcc` should print `cc: no files to process`.

## 2. Start the QEMU target

A small 1 GB image with your ssh key for root (the quick start image asks for 4 GB of RAM):

```sh
sudo apt install -y qemu-system-x86 bridge-utils net-tools dnsmasq-base
ssh-keygen -t ed25519 -N "" -f ~/.ssh/id_ed25519      # skip if you have a key
mkdir -p ~/rg-vm && cd ~/rg-vm
mkqnximage --type=qemu --arch=x86_64 --ram=1G --hostname=rehabguard --ssh-ident=$HOME/.ssh/id_ed25519.pub
# once per WSL start: the bridge QEMU uses, and DHCP on it
sudo ~/qnx800/host/common/mkqnximage/qemu/net.sh /usr/lib/qemu/qemu-bridge-helper /etc/qemu/bridge.conf nat
sudo dnsmasq --interface=br0 --bind-interfaces --except-interface=lo --port=0 --dhcp-range=172.31.1.2,172.31.1.254
setsid -f mkqnximage --run=-h > /tmp/qemu.log 2>&1 < /dev/null   # headless, keeps running
mkqnximage --getip           # prints the target IP (172.31.1.x); the host is 172.31.1.1
```

On WSL, the `dnsmasq` line inside `net.sh` fails (it names `lo0`, and WSL's own DNS holds port 53), so the line above starts DHCP only.

## 3. Build and test

```sh
git clone https://github.com/black1plague2/rehabguard-qnx && cd rehabguard-qnx
make                          # build/x86_64/rg-plant, rg-supervisor, rg-controller, rg-telemetry
make test-host                # safety rules + closed loop tests on the host (131 C checks plus 13 Python tests; prints the C total)
make test-qnx                 # same tests built for QNX; copy build/x86_64/rg-*tests to the target and run them
```

## 4. Deploy and run

```sh
RG_TEST=1 RG_PEER=<host-ip-as-seen-by-target> qnx/deploy.sh <target-ip>
ssh root@<target-ip> cat /dev/rehab/joint0     # read the joint through the resource manager
ssh root@<target-ip> slog2info -b rehabguard   # the supervisor's safety log
```

- `RG_TEST=1` turns on fault injection for testing. Leave it out and the supervisor refuses it.
- `RG_PEER` is the one remote address telemetry accepts. Without it, only connections from the target itself are allowed.
- `deploy.sh` creates a random shared secret in `~/.config/rehabguard/token` (outside the repo) and copies it to the target. `host/bridge.py` reads the same file and sends it first; telemetry refuses clients without it.
- The watchdog defaults to 20 ms in `deploy.sh` because QEMU is not real time. On real hardware use `RG_WATCHDOG_US=5000`.
- The plain launcher is the default (`RG_SLM=0`): it restarts the controller with a shell loop. SLM is optional (`RG_SLM=1`) and unverified: its file has not been checked on the target.

### Check the isolation on the target

```sh
ls -l /dev/rehab/joint0                         # owner 1101 (supervisor), mode rw-r--r--
pidin -p rg-supervisor -F "%a %U"               # running as uid 1101, not root
on -u 1103 sh -c 'echo > /dev/rehab/joint0'     # telemetry's user cannot open the drive for writing
```

## 5. Dashboard

```sh
python3 host/bridge.py --target <target-ip>:7070 --ssh root@<target-ip>
# open http://localhost:8080
```

Optional Gemini (host only): `pip install google-genai`, `gcloud auth application-default login`, `export GOOGLE_CLOUD_PROJECT=<your project>`. Without it the dashboard uses an offline summary built in.

## No QNX yet? Host simulation

The same safety and model code runs on a normal PC so you can try the dashboard. It is clearly labelled "HOST SIMULATION (not QNX)" and has no real time behaviour.

```sh
make sim                      # builds build/host/hostsim (hostsim.exe on Windows)
python3 host/bridge.py --sim
```

## Status of the QNX specific files

| File | Status |
|---|---|
| `src/plant`, `src/supervisor`, `src/controller`, `src/telemetry` | built with `qcc -Vgcc_ntox86_64` (no warnings) and run on the QEMU target, 11 Dec |
| `qnx/start.sh` (plain launcher, `RG_SLM=0`) | the supported way to start, run on the target; uses only `on`, `waitfor`, `slay`; `start.sh stop` stops it |
| `qnx/slm/rehabguard-slm.xml` | element names to be checked against the SLM reference on the target |

## Prescription and evidence
- `qnx/deploy.sh` copies `qnx/rx/patient_01.rx` (or `RG_RX=<file>`) to the target as `/data/rehabguard/etc/patient.rx`, owned by root. The supervisor reads it with `-f` before dropping privileges and refuses to start if any line is wrong.
- The simulator reads the same file: `python3 host/bridge.py --sim` (or `--rx <file>`).
- After deploying with `RG_TEST=1`: `sh qnx/evidence.sh root@<target-ip> > docs/evidence/run.txt` captures the raw proof used in the video.

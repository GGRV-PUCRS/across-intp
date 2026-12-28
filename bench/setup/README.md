# bench/setup -- Hetzner Server Auction bootstrap

End-to-end recipe for taking a freshly-rented Hetzner SB box (Xeon Gold 5412U)
from the Rescue System to a fully provisioned dual-OS testbed for the IntP
experiments.

## What this directory contains

| File                          | Purpose                                                     |
| ----------------------------- | ----------------------------------------------------------- |
| `installimage-jammy.conf`     | Hetzner installimage config: Ubuntu 22.04 onto `nvme0n1`    |
| `installimage-noble.conf`     | Hetzner installimage config: Ubuntu 24.04 onto `nvme1n1`    |
| `setup-host.sh`               | Auto-detecting bootstrap script for either OS               |
| `setup-host-legacy.sh`        | Minimal idempotent bootstrap for the U22 / kernel 5.15 leg of the legacy-V0 campaign |
| `Dockerfile.bench`            | LEAN bench-tenant container image (stress-ng + bench deps; NOT the heavy `intp-full`) |
| `lxc-bench.cloud-init.yaml`   | cloud-init user-data baking the same bench deps into an LXC/Incus tenant |
| `vm-bench.cloud-init.yaml`    | cloud-init turning an Ubuntu 24.04 cloud image into a bench VM (HWE kernel + bench deps) |
| `build-bench-vm.sh`           | Idempotent builder: cloud image + `vm-bench.cloud-init.yaml` -> `intp-bench-vm.qcow2` |
| `publish-images.sh`           | Operator-invoked: build + (with `--publish`) push image to GHCR / upload qcow2 to a GH release |

## Read flow (docs -> findings)

Use this chain when moving from setup instructions to evidence and analysis:

1. Repository overview: `README.md`
2. Bench orchestration and outputs: `bench/README.md`
3. Findings index: `bench/findings/README.md`
4. V0 baseline diagnosis: `bench/findings/v0-baseline-failure-diagnosis.md`
5. V1 reliability diagnosis: `bench/findings/v1-modernization-reliability-findings.md`

## Why two disks, two OSes

V0 (the original SystemTap probe) relies on the `cqm_rmid` field in
`struct hw_perf_event`. When this setup was written, we thought that kernel
6.8 removed it, and chose 6.5 for the V0 baseline. It went away in 4.14, so
V0 does not compile on 6.5 either
([diagnosis](../findings/v0-baseline-failure-diagnosis.md)). In the study,
V0.2 took its place, on the stock kernel 5.15 of Ubuntu 22.04
(`setup-host-legacy.sh`). V0.1..V3 are designed against 6.8.

Rather than juggle GRUB entries on a single disk, we use the box's two NVMe
drives: `nvme0n1` for the V0 baseline OS (Ubuntu 22.04 + HWE 6.5, newest
pre-6.8 with full Sapphire Rapids uncore IMC support), `nvme1n1` for the
modern OS (Ubuntu 24.04 + 6.8 stock). Switching between them is a boot-order
toggle in Hetzner Robot.

## Workflow

### 1. Reboot the box into the Rescue System

In Hetzner Robot, activate "Rescue system (English)", then reboot. SSH into
the rescue ramdisk as `root` using the IP and the password Robot showed you.

### 2. Image the V0 baseline disk (nvme0n1)

From rescue:

```bash
# Edit the SSHKEYS_URL or SSHKEYS line if you want unattended ssh access on
# first boot of the installed system.
$EDITOR /tmp/installimage-jammy.conf   # or paste it inline

# (transfer the config from this repo or paste it directly)
installimage -a -c /tmp/installimage-jammy.conf
```

`-a` is "automatic mode" -- it runs to completion without the curses UI.
The install takes ~5 minutes. When it finishes, type `reboot` to drop out
of rescue and into the freshly installed Ubuntu 22.04.

If `nvme0n1` is not the actual device for slot 1 on your unit, check
`lsblk` in rescue and adjust `DRIVE1` in the config.

### 3. First boot of Ubuntu 22.04 -- bootstrap

```bash
# Now SSH'd into the installed 22.04
apt-get update && apt-get install -y git
git clone <this-repo-url> ~/intp
sudo bash ~/intp/bench/setup/setup-host.sh
```

This pass installs HWE 6.5, holds it via `apt-mark`, points GRUB at it, and
exits asking for a reboot.

```bash
sudo reboot
```

### 4. Second boot -- on kernel 6.5 -- finish bootstrap

```bash
uname -r          # should now report 6.5.0-XX-generic
sudo bash ~/intp/bench/setup/setup-host.sh
```

This pass installs SystemTap 5.2 from source plus matching debuginfo, the
bench-script dependencies (stress-ng, perf, sysstat, etc.), optional Docker
+ qemu for the container/VM envs, mounts resctrl, sets
`perf_event_paranoid=-1`, builds v2, and runs a smoke test of `stap`.

Ubuntu 22.04's packaged SystemTap 4.6 does not build cleanly against the
Jammy HWE 6.5 kernel used for the V0 baseline, so the bootstrap upgrades only
the SystemTap toolchain, not the V0 probe itself.

You can now run the V0 sweep:

```bash
sudo ~/intp/bench/run-intp-bench.sh --variants v0 --env bare \
    --output-dir ~/results/v1-baseline
```

### 5. Reboot back into rescue, image the modern disk (nvme1n1)

In Robot, activate the Rescue System again and reboot. Then:

```bash
# sanity-check the disk names before writing the second install
lsblk -d -o NAME,SIZE,MODEL

# copy the Noble config from your workstation if needed
scp bench/setup/installimage-noble.conf root@<server-ip>:/tmp/

# optionally paste your public key into SSHKEYS or SSHKEYS_URL
$EDITOR /tmp/installimage-noble.conf

# validate in the curses UI first if you want to inspect the parsed fields
installimage -c /tmp/installimage-noble.conf

# then run unattended
installimage -a -c /tmp/installimage-noble.conf
reboot
```

This config targets only `nvme1n1`. It includes its own UEFI ESP and installs
GRUB only onto that disk, so it does not overwrite the `nvme0n1` baseline.
Before the reboot after imaging, set the boot disk to `nvme1n1` in Robot if
you want the next boot to land directly in Ubuntu 24.04.

### 6. First (and only) boot of Ubuntu 24.04 -- bootstrap

```bash
apt-get update && apt-get install -y git
git clone <this-repo-url> ~/intp
sudo bash ~/intp/bench/setup/setup-host.sh
```

24.04 ships with kernel 6.8, no pinning needed. The script installs
SystemTap (V0.1/V1), bpftrace (V3.1), the libbpf+clang+pahole toolchain (V3),
mounts resctrl, builds v2 and v3, and self-tests each.

```bash
sudo ~/intp/bench/run-intp-bench.sh \
    --variants v0.1,v1,v2,v3.1,v3 \
    --env bare,container \
    --output-dir ~/results/modern
```

### 7. Switching between OSes during the experiment campaign

In Hetzner Robot:

1. Open the server in Robot.
2. Change the next boot disk / boot order to the target NVMe.
3. Reboot the machine.

Operationally:

- Set the boot disk to `nvme0n1` and reboot to enter Ubuntu 22.04 for V0.
- Set the boot disk to `nvme1n1` and reboot to enter Ubuntu 24.04 for V0.1..V3.

This is disk-switching rather than a shared on-screen GRUB menu: each OS is
installed independently on its own drive with its own bootloader.

Keep the two `results/` trees side by side. The plotter merges them when
pointed at a parent directory.

## Bench-tenant image definitions (container / cross-deployment envs)

The container / container-podman / container-lxc / container-k8s / vm envs run
the workload inside a tenant. By default the harness uses **stock `ubuntu:24.04`**
and apt-installs `stress-ng` on every rep (slow). These image definitions pre-bake
the bench deps so that per-run cost disappears. They are **opt-in**: the harness
defaults (`CONTAINER_IMAGE=ubuntu:24.04`, `INTP_BENCH_PODMAN_IMAGE=ubuntu:24.04`,
`LXC_IMAGE=ubuntu:24.04`, `VM_IMAGE=` unset) are unchanged -- you point at the
lean images via env vars. `Dockerfile.bench` is an OCI image, so it serves both
the docker (`container`) and podman (`container-podman`) envs unchanged.

Matching the host: containers/LXC **share the host kernel**, so 6.17 HWE is
automatic and nothing kernel-related is baked in. A **VM has its own kernel**,
so the VM image installs the HWE kernel (`linux-generic-hwe-24.04`) to track the
host's 6.17 line. All three carry the same userspace bench deps
(`stress-ng iperf3 sysstat numactl bc procps iproute2`), matching what
`setup-host.sh` installs on the bare host.

These are the LEAN tenants -- they do NOT contain the heavy HDFS/Spark/HiBench
stack. That all-in-one path stays in `bench/deploy/` (`Dockerfile.full`,
`build-full-image.sh`, `build-full-vm.sh`) for the `container-full` / `vm-full`
envs and is untouched.

### Container (docker) -- `Dockerfile.bench`

```bash
docker build -f bench/setup/Dockerfile.bench \
    -t ghcr.io/ggrv-intp/intp-bench:24.04 bench/setup

INTP_BENCH_CONTAINER=ghcr.io/ggrv-intp/intp-bench:24.04 \
    sudo bash bench/run-intp-bench.sh --env container --variants v2,v3.2 ...
```

The image's `ubuntu:24.04` base can be digest-pinned for byte-for-byte repro
(see the commented `FROM ... @sha256:` line in the Dockerfile).

### Container-podman (rootful Podman) -- `Dockerfile.bench`

Podman is a **daemonless, OCI-compatible** runtime, so it consumes the *same*
`Dockerfile.bench` image as the docker env -- no separate definition. Run as
root (the harness runs as root) podman places the container in **host-visible
cgroup v2 cgroups**, so the host-side profiler attributes its PID/cgroup exactly
like the docker env (`--pid=host`). Being daemonless, it has no idle runtime
daemon, so a container-podman campaign needs no quiesce step (see
`run-big-batch.sh`); podman also brings CRIU-based checkpoint/live-migration
that docker lacks.

```bash
podman build -f bench/setup/Dockerfile.bench \
    -t ghcr.io/ggrv-intp/intp-bench:24.04 bench/setup

INTP_BENCH_PODMAN_IMAGE=ghcr.io/ggrv-intp/intp-bench:24.04 \
    sudo bash bench/run-intp-bench.sh --env container-podman --variants v2,v3.2 ...
```

Override the client binary with `INTP_BENCH_PODMAN_BIN` (default `podman`); the
image defaults to `ubuntu:24.04` (`INTP_BENCH_PODMAN_IMAGE`), with apt-install
on the fly when not using the pre-baked image -- identical to the docker path.

### Container-lxc (LXD / Incus) -- `lxc-bench.cloud-init.yaml`

```bash
# LXD:
lxc launch ubuntu:24.04 intp-bench-lxc \
    --config=cloud-init.user-data="$(cat bench/setup/lxc-bench.cloud-init.yaml)"
# Incus:
incus launch images:ubuntu/24.04 intp-bench-lxc \
    --config=cloud-init.user-data="$(cat bench/setup/lxc-bench.cloud-init.yaml)"

# Snapshot it to a reusable image alias, then point the harness at it:
lxc publish intp-bench-lxc --alias intp-bench
INTP_BENCH_LXC_IMAGE=intp-bench \
    sudo bash bench/run-intp-bench.sh --env container-lxc --variants v2,v3.2 ...
```

### Container-k8s (Kubernetes / k3s) -- `Dockerfile.bench`

The `container-k8s` env runs the bench tenant as a **Kubernetes pod**, backed by
**k3s** -- a lightweight single-binary Kubernetes that bundles `kubectl`,
`crictl`, and an embedded `containerd`. k3s is the vehicle so a one-line install
brings up the whole control plane + node runtime without a separate
kubeadm/containerd setup.

This is the **deepest cgroup nesting** of any env: the in-pod `stress-ng`
process lands at
`kubepods.slice/kubepods-<qos>.slice/kubepods-<qos>-pod<uid>.slice/cri-containerd-<id>.scope`.
It therefore exercises the per-cgroup attribution path (v2.1's cgroup targeting
and v3.3's ancestor-cgid gate + `target_level`) against the most nested layout
the campaign covers. No profiler change is needed: the launcher resolves the
in-pod `stress-ng` host-PID-namespace PID via `crictl inspect`, and the
host-side profiler self-resolves that deep cgroup from the PID exactly as it
does for the docker/podman envs.

k3s is **opt-in** and never installed by default. Install it with the
`--with-k8s` flag (mirroring `--with-scx`):

```bash
sudo bash bench/setup/setup-host.sh --with-k8s
```

`Dockerfile.bench` is an OCI image, so the same image serves the docker, podman,
and k8s envs. By default the k8s leg mirrors the docker path: it uses a stock
`docker.io/library/ubuntu:24.04` (`INTP_BENCH_K8S_IMAGE`) and apt-installs
`stress-ng` in the pod command on every rep, so no pre-baked image is required.
To skip the per-run install, make the bench image available to k3s's embedded
containerd:

```bash
# Import the locally built bench image into k3s's containerd:
docker save ghcr.io/ggrv-intp/intp-bench:24.04 -o /tmp/intp-bench.tar
sudo k3s ctr images import /tmp/intp-bench.tar
# or pull the published image from GHCR (see publish-images.sh below):
#   ghcr.io/ggrv-intp/intp-bench:24.04

INTP_BENCH_K8S_IMAGE=ghcr.io/ggrv-intp/intp-bench:24.04 \
    sudo bash bench/run-intp-bench.sh --env container-k8s --variants v2,v3.2 ...
```

Override the API client with `INTP_BENCH_KUBECTL` (default `kubectl`; on a
k3s-only host use `INTP_BENCH_KUBECTL='k3s kubectl'`), the CRI client with
`INTP_BENCH_CRICTL` (default `crictl`, bundled with k3s), and the namespace with
`INTP_BENCH_K8S_NS` (default `intp-bench`).

`k3s.service` runs the kubelet, containerd, and control plane, so it is a **heavy
idle daemon**: for non-k8s campaigns it is quiesced like docker/lxd/incus (see
`run-big-batch.sh` and `bench/deploy/host-services.sh`), and a `container-k8s`
campaign keeps it running.

### VM (qemu) -- `vm-bench.cloud-init.yaml` + `build-bench-vm.sh`

```bash
# Build a lean qcow2 from the Ubuntu 24.04 cloud image + the cloud-init above:
sudo bash bench/setup/build-bench-vm.sh         # -> /var/lib/intp/intp-bench-vm.qcow2
# Optional: bake the full profiler toolchain by running setup-host.sh in-guest:
INCLUDE_SETUP_HOST=1 sudo bash bench/setup/build-bench-vm.sh

INTP_BENCH_VM_IMAGE=/var/lib/intp/intp-bench-vm.qcow2 \
    sudo bash bench/run-intp-bench.sh --env vm --variants v2,v3.2 ...
```

Exact 6.17 parity may need a mainline kernel (HWE is the supported
approximation) -- see the header of `vm-bench.cloud-init.yaml`.

### Publishing as packages -- `publish-images.sh`

To share the lean images, `publish-images.sh` builds them and (with
`--publish`) pushes the container image to GHCR and uploads the qcow2 to a
GitHub release:

```bash
# Default: build locally + PRINT the push/upload commands (nothing outward):
bash bench/setup/publish-images.sh
bash bench/setup/publish-images.sh --vm        # also build the bench VM qcow2

# Operator only: actually push to GHCR + upload to a GH release.
# Requires YOUR `docker login ghcr.io` and `gh auth login`; uploads multi-GB:
bash bench/setup/publish-images.sh --vm --publish
```

The `--publish` path is gated behind the flag and prints a loud banner: it is
never run by the harness or CI, since it needs the operator's GitHub auth and
bandwidth.

## Optional flags

`setup-host.sh` accepts:

| Flag                | Effect                                                              |
| ------------------- | ------------------------------------------------------------------- |
| `--profile legacy`  | Force the 22.04 / V0 path even if `/etc/os-release` says otherwise. |
| `--profile modern`  | Force the 24.04 / V0.1..V3 path.                                      |
| `--no-optional`     | Skip Docker + qemu + cloud-utils (smaller install).                 |
| `--no-build`        | Skip `make` of v2 / v3.                                             |
| `--no-debuginfo`    | Skip the ddebs repo and matching dbgsym package. SystemTap probes
                       lose access to a lot of internal symbols; only use this if you
                       intend to run C-ABI/bpftrace/ebpf-ring only.                  |
| `--with-scx`        | Opt-in heavy: also install the sched_ext/scx scheduler tooling
                       (rustup/cargo) for the future IADA/scheduler leg. Not installed
                       by default.                                                       |
| `--with-k8s`        | Opt-in heavy: also install k3s (lightweight single-binary
                       Kubernetes bundling kubectl/crictl/containerd) for the
                       `container-k8s` env. Not installed by default; `k3s.service` is
                       a heavy daemon quiesced for non-k8s campaigns.                    |

## Sanity check after step 4 / step 6

The script's self-test prints a summary like:

```
[hh:mm:ss]   stap        OK
[hh:mm:ss]   v2          OK (cpu=procfs blk=tracepoint mbw=imc llcocc=resctrl ...)
[hh:mm:ss]   resctrl     OK
[hh:mm:ss]   BTF         OK              (modern only)
[hh:mm:ss]   paranoid    -1
```

Anything reporting `FAIL` or `missing` will narrow the variant set you
can run -- e.g. no BTF means bpftrace / ebpf-ring will refuse to attach.

## Legacy U22 host (legacy-V0 campaign)

When the operator boots the box into the Ubuntu 22.04 / kernel 5.15
disk for the V0 measurement leg, the full `setup-host.sh` is overkill
and risks touching things the legacy host should not change.
`setup-host-legacy.sh` is the minimal idempotent helper for that leg.

```bash
# 1. Confirm you're on the right kernel.
uname -r                                        # expect 5.15.*

# 2. Bootstrap: SystemTap >= 4.6, kernel-headers + dbgsym for the
#    running kernel, perf_event_paranoid=-1 and kernel.sysrq=1 in
#    /etc/sysctl.d/99-intp-legacy.conf, and a checkout of the
#    legacy-v0-campaign branch.
sudo bash bench/setup/setup-host-legacy.sh

# 3. Run the host-side preflight against V0 specifically.
shared/intp-preflight.sh --variant v0

# 4. Smoke test: one V0 rep against a short stress-ng workload.
INTP_BENCH_V0_DEEP_CLEANUP_EVERY=1 \
  bench/run-intp-bench.sh \
    --stages solo --variants v0 --envs bare \
    --workloads app10_search --reps 1 --duration 30
```

If something on the host tracks connections, as Docker does, also run
`sysctl -w net.netfilter.nf_conntrack_max=1048576` before a campaign with the pair
`net_v_net`. The stress-ng of Ubuntu 22.04 fills the default table, and the pair
then stands still (DECISIONS.md D57, item 2). The harness warns when this can happen.

What `setup-host-legacy.sh` deliberately does not do: touch GRUB or
boot order, install bpftrace / libbpf-dev (ebpf-ring / bpftrace are not in scope
on the legacy host), or build any of the modern variants. It is safe
to re-run; every step is a check-then-apply.

## Things this script deliberately does *not* do

- **No firewall changes**: container / VM env may need iptables tweaks if
  you run iperf-style network workloads with strict policies. We assume an
  open Hetzner SB without UFW.
- **No NTP setup**: rely on the distribution default (systemd-timesyncd).
  The bench script timestamps with monotonic plus wallclock; small drift
  doesn't affect within-run analysis.
- **No tuned profile**: Hetzner SB boxes don't ship with `tuned`. The harness
  sets the CPU governor to `performance` for its runs and puts the old one back
  (`INTP_BENCH_SET_CPU_GOVERNOR=0` leaves it alone). Turbo stays on, and with it
  the clock falls as more CPUs become busy, unless the deep idle states of the host
  are off. `INTP_BENCH_CPU_MAX_KHZ` holds it below a limit for the runs
  ([DECISIONS.md](../../DECISIONS.md) D56), and `bench/cause-tests/busy-cores.sh`
  shows whether the host needs one. For a measurement outside the harness, set the
  governor with `cpupower frequency-set -g performance`.
- **No Hetzner Robot API automation**: triggering rescue mode and boot
  device toggles is a 2-click action in the web UI; scripting it would
  pull in the Robot API key as a dependency and isn't worth it for two
  reboots over the entire campaign.

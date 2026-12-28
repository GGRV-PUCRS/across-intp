#!/bin/bash
# -----------------------------------------------------------------------------
# intp-detect.sh -- Hardware capability detection for IntP
#
# Auto-detects hardware capabilities relevant to IntP's 7 interference metrics.
# Outputs shell variables in INTP_VAR=value format that can be eval'd.
#
# Usage:
#   eval $(./intp-detect.sh)
#   echo "NIC speed: ${INTP_NIC_SPEED_MBPS} Mbps"
#
# Detected capabilities:
#   - NIC speed (for netp normalization)
#   - LLC size (for llcocc normalization)
#   - RDT/PQoS support flags (for mbw, llcocc via resctrl)
#   - CPU vendor (Intel, AMD, ARM)
#   - Socket count
#   - Memory bandwidth estimate (for mbw normalization)
#
# INTP_BENCH_MEM_BW_MAX_BPS (bytes/s) replaces the memory bandwidth found here.
# The harness sets it to the value of the whole campaign, because the SystemTap
# variants run this script again before each of their runs (D57).
#
# The options below make a pipeline fail when its last command stops reading
# before the others are done. Read the whole output of a command first, and then
# look for something in it: `dmidecode | grep -m1` lost the speed that it had
# found, in some runs and not in others.
# -----------------------------------------------------------------------------

set -euo pipefail

# -- NIC speed detection ------------------------------------------------------
# The default-route interface (else a physical one that is up) and its speed.

detect_nic() {
    local iface="" speed name

    # The interface of the IPv4 default route with the lowest metric, as the
    # variants and intp choose it. Globbing /sys/class/net took the first
    # interface that was up by name, which on a k3s host is the cni0 bridge.
    iface=$(awk 'NR > 1 && $2 == "00000000" && $8 == "00000000" &&
                 substr($4, length($4), 1) ~ /[13579bBdDfF]/ { if (b == "" || $7 + 0 < m) { b = $1; m = $7 + 0 } }
                 END { print b }' /proc/net/route 2>/dev/null || true)

    # Without one: the first physical interface that is up, by name, then the
    # first that is up, then the first non-lo interface.
    if [ -z "$iface" ]; then
        local up="" any=""
        for iface_path in /sys/class/net/*/; do
            name=$(basename "$iface_path")
            [ "$name" = "lo" ] && continue
            [ -z "$any" ] && any=$name
            [ "$(cat "/sys/class/net/$name/operstate" 2>/dev/null)" = "up" ] || continue
            [ -z "$up" ] && up=$name
            if [ -e "/sys/class/net/$name/device" ]; then iface=$name; break; fi
        done
        [ -z "$iface" ] && iface=${up:-$any}
    fi

    if [ -z "${iface:-}" ]; then
        echo "INTP_NIC_IFACE=none"
        echo "INTP_DEFAULT_NIC_IFACE=none"
        echo "INTP_NIC_SPEED_MBPS=1000"
        return
    fi

    echo "INTP_NIC_IFACE=$iface"
    echo "INTP_DEFAULT_NIC_IFACE=$iface"

    speed=$(cat "/sys/class/net/$iface/speed" 2>/dev/null) || speed=""
    if [ -n "$speed" ] && [ "$speed" -gt 0 ] 2>/dev/null; then
        echo "INTP_NIC_SPEED_MBPS=$speed"
    else
        # Default to 1 Gbps if speed detection fails
        echo "INTP_NIC_SPEED_MBPS=1000"
    fi
}

# -- LLC size detection --------------------------------------------------------
# Find the highest-level cache (LLC) and read its size from sysfs topology.

detect_llc() {
    local max_level=0
    local llc_index=""
    local cache_dir="/sys/devices/system/cpu/cpu0/cache"

    if [ ! -d "$cache_dir" ]; then
        echo "INTP_LLC_SIZE_KB=0"
        echo "INTP_LLC_LEVEL=0"
        return
    fi

    for index_dir in "$cache_dir"/index*; do
        [ -d "$index_dir" ] || continue
        local level
        level=$(cat "$index_dir/level" 2>/dev/null) || continue
        if [ "$level" -gt "$max_level" ] 2>/dev/null; then
            max_level=$level
            llc_index=$index_dir
        fi
    done

    if [ -z "$llc_index" ]; then
        echo "INTP_LLC_SIZE_KB=0"
        echo "INTP_LLC_LEVEL=0"
        return
    fi

    local size_str
    size_str=$(cat "$llc_index/size" 2>/dev/null) || size_str="0K"

    # Parse size string (e.g., "36864K", "32M")
    local size_kb=0
    if echo "$size_str" | grep -q 'K$'; then
        size_kb=$(echo "$size_str" | sed 's/K$//')
    elif echo "$size_str" | grep -q 'M$'; then
        local size_mb
        size_mb=$(echo "$size_str" | sed 's/M$//')
        size_kb=$((size_mb * 1024))
    else
        size_kb=$size_str
    fi

    echo "INTP_LLC_SIZE_KB=$size_kb"
    echo "INTP_LLC_LEVEL=$max_level"
}

# -- RDT/PQoS support detection -----------------------------------------------
# Check /proc/cpuinfo flags for Intel RDT and AMD PQoS features.

detect_rdt() {
    local flags
    flags=$(grep -m1 '^flags' /proc/cpuinfo 2>/dev/null | cut -d: -f2) || flags=""

    local has_cqm=0 has_cqm_occup=0 has_cqm_mbm=0 has_cat_l3=0 has_mba=0

    echo "$flags" | grep -qw 'cqm' && has_cqm=1
    echo "$flags" | grep -qw 'cqm_occup_llc' && has_cqm_occup=1
    echo "$flags" | grep -qw 'cqm_mbm_total' && has_cqm_mbm=1
    echo "$flags" | grep -qw 'cat_l3' && has_cat_l3=1
    echo "$flags" | grep -qw 'mba' && has_mba=1

    echo "INTP_RDT_CQM=$has_cqm"
    echo "INTP_RDT_CQM_OCCUP=$has_cqm_occup"
    echo "INTP_RDT_CQM_MBM=$has_cqm_mbm"
    echo "INTP_RDT_CAT_L3=$has_cat_l3"
    echo "INTP_RDT_MBA=$has_mba"

    # Resctrl availability
    if [ -d /sys/fs/resctrl ] || grep -q resctrl /proc/filesystems 2>/dev/null; then
        echo "INTP_RESCTRL_AVAILABLE=1"
    else
        echo "INTP_RESCTRL_AVAILABLE=0"
    fi

    # Resctrl mounted
    if mountpoint -q /sys/fs/resctrl 2>/dev/null; then
        echo "INTP_RESCTRL_MOUNTED=1"
    else
        echo "INTP_RESCTRL_MOUNTED=0"
    fi
}

# -- CPU vendor detection ------------------------------------------------------

detect_cpu_vendor() {
    local vendor
    vendor=$(grep -m1 'vendor_id' /proc/cpuinfo 2>/dev/null | awk '{print $NF}') || vendor=""

    if [ -z "$vendor" ]; then
        # ARM does not have vendor_id, check for Implementer
        local implementer
        implementer=$(grep -m1 'CPU implementer' /proc/cpuinfo 2>/dev/null | awk '{print $NF}') || implementer=""
        if [ -n "$implementer" ]; then
            vendor="ARM"
        else
            vendor="unknown"
        fi
    fi

    echo "INTP_CPU_VENDOR=$vendor"

    # Model name
    local model
    model=$(grep -m1 'model name' /proc/cpuinfo 2>/dev/null | cut -d: -f2 | sed 's/^ //') || model="unknown"
    # Sanitize for shell safety (remove special chars)
    model=$(echo "$model" | tr -cd '[:alnum:] ._@-')
    echo "INTP_CPU_MODEL=\"$model\""
}

# -- Socket count detection ----------------------------------------------------

detect_sockets() {
    local sockets=1

    if command -v lscpu >/dev/null 2>&1; then
        sockets=$(lscpu 2>/dev/null | grep '^Socket(s):' | awk '{print $NF}') || sockets=1
    fi

    if [ -z "$sockets" ] || [ "$sockets" -lt 1 ] 2>/dev/null; then
        # Fallback: count unique physical package IDs
        if [ -d /sys/devices/system/cpu ]; then
            sockets=$(cat /sys/devices/system/cpu/cpu*/topology/physical_package_id 2>/dev/null | sort -u | wc -l) || sockets=1
        fi
    fi

    echo "INTP_SOCKET_COUNT=${sockets:-1}"

    # Online CPU count
    local cpus
    cpus=$(nproc 2>/dev/null) || cpus=1
    echo "INTP_CPU_COUNT=$cpus"
}

# -- Memory bandwidth estimation -----------------------------------------------
# ceiling (MB/s) = populated memory channels of every socket x MT/s x width/8
#
# Channels are the ones holding a DIMM, not the ones the controllers have: a
# host with 2 of 8 channels populated per socket peaks at a quarter of what
# its uncore_imc boxes suggest (C41). Channel sources, best first:
#   1. EDAC: distinct (memory controller, channel) pairs whose DIMM has a size;
#   2. dmidecode type 17 (root): populated DIMMs, capped at uncore_imc boxes x
#      sockets when two DIMMs share a channel;
#   3. uncore_imc_<N> boxes x sockets: every channel assumed populated.
# The speed needs dmidecode (root); without it the ceiling is the flagged
# placeholder below. intp's detect.c applies the same rule.
# INTP_DETECT_SYSFS replaces /sys (for tests).

detect_memory_bw() {
    case "${INTP_BENCH_MEM_BW_MAX_BPS:-}" in
        ''|*[!0-9]*) ;;
        *)
            echo "INTP_MEM_BW_MBPS=$((INTP_BENCH_MEM_BW_MAX_BPS / 1000000))"
            echo "INTP_MEM_BW_SOURCE=given:INTP_BENCH_MEM_BW_MAX_BPS"
            echo "INTP_MEM_BW_FALLBACK=0"
            return ;;
    esac
    local sys=${INTP_DETECT_SYSFS:-/sys}
    local bw_mbps=0 source="" fallback=0
    local sockets boxes=0 edac=0 dimms=0 speed="" width="" channels=0 how=""
    local d n

    sockets=$(cat "$sys"/devices/system/cpu/cpu[0-9]*/topology/physical_package_id 2>/dev/null | sort -u | wc -l)
    [ "${sockets:-0}" -ge 1 ] 2>/dev/null || sockets=1

    # uncore_imc_<N> only: uncore_imc_free_running_<N> are pseudo PMUs over the
    # same controllers. One PMU per box index covers every socket.
    for d in "$sys"/devices/uncore_imc_*; do
        n=${d##*/uncore_imc_}
        case $n in ''|*[!0-9]*) continue ;; esac
        [ -d "$d" ] && boxes=$((boxes + 1))
    done

    # A populated DIMM whose location names no channel makes EDAC unusable.
    edac=$(
        for f in "$sys"/devices/system/edac/mc/mc[0-9]*/dimm[0-9]*/size \
                 "$sys"/devices/system/edac/mc/mc[0-9]*/rank[0-9]*/size; do
            [ -r "$f" ] || continue
            [ "$(cat "$f" 2>/dev/null)" -gt 0 ] 2>/dev/null || continue
            d=${f%/size}
            n=$(sed -n 's/.*channel \([0-9][0-9]*\).*/\1/p' "$d/dimm_location" 2>/dev/null)
            if [ -n "$n" ]; then echo "${d%/*}:$n"; else echo nochannel; fi
        done | sort -u | awk '$0 == "nochannel" { bad = 1; next } { n++ } END { print bad ? 0 : n + 0 }'
    )

    if command -v dmidecode >/dev/null 2>&1 && [ "$(id -u)" -eq 0 ]; then
        # "Size: 32 GB" marks a populated slot; "Volatile Size:" is another
        # field, and "Speed:" is the module's rating, not the configured
        # speed. "Configured Clock Speed" is the dmidecode < 3.1 label.
        local dmi
        dmi=$(dmidecode --type 17 2>/dev/null) || dmi=""
        dimms=$(printf '%s\n' "$dmi" | grep -c -E '^[[:space:]]*Size: [0-9]') || dimms=0
        speed=$(printf '%s\n' "$dmi" | sed -n -E 's/^[[:space:]]*Configured (Memory|Clock) Speed: ([0-9]+).*/\2/p' | sort -n | tail -1)
        width=$(printf '%s\n' "$dmi" | sed -n -E 's/^[[:space:]]*Data Width: ([0-9]+).*/\1/p' | awk 'NR == 1')
    fi
    width=${width:-64}

    if [ "${edac:-0}" -gt 0 ]; then
        channels=$edac how=edac
    elif [ "$dimms" -gt 0 ] && [ "$boxes" -gt 0 ] && [ "$dimms" -gt $((boxes * sockets)) ]; then
        channels=$((boxes * sockets)) how="${dimms}dimms-capped-${boxes}imc-x${sockets}sockets"
    elif [ "$dimms" -gt 0 ]; then
        channels=$dimms how="${dimms}dimms"
    elif [ "$boxes" -gt 0 ]; then
        channels=$((boxes * sockets)) how="${boxes}imc-x${sockets}sockets-population-unknown"
    fi

    if [ -n "$speed" ] && [ "$speed" -gt 0 ] 2>/dev/null && [ "$channels" -gt 0 ]; then
        bw_mbps=$(( speed * width / 8 * channels ))
        source="dmidecode:${speed}MT/s,${width}bit,${channels}ch:${how}"
    fi

    if [ "$bw_mbps" -eq 0 ]; then
        # Conservative default: assume DDR4-2666 dual-channel
        # 2666 MT/s * 64 bits / 8 bytes * 2 channels = 42656 MB/s
        # This value is a PLACEHOLDER, not a measurement: on the Sapphire
        # Rapids testbed it understated the ceiling ~6.6x and silently
        # rescaled every v3.3 mbw cell of the banked cross-deployment
        # campaign (DECISIONS-container C34). It is therefore flagged, and
        # run-intp-bench.sh refuses to start a campaign on it unless the
        # operator passes an explicit ceiling.
        bw_mbps=42656
        fallback=1
        # One word: a space or a parenthesis ends the eval of the callers.
        if ! command -v dmidecode >/dev/null 2>&1; then
            source="fallback:DDR4-2666x2ch:dmidecode-missing"
        elif [ "$(id -u)" -ne 0 ]; then
            source="fallback:DDR4-2666x2ch:dmidecode-needs-root"
        else
            source="fallback:DDR4-2666x2ch:dmidecode-gave-no-speed"
        fi
        echo "WARNING: memory-bandwidth ceiling is a placeholder ($source);" \
             "pass an explicit ceiling (INTP_BENCH_MEM_BW_MAX_BPS / --mem-bw-max-bps)" >&2
    fi

    echo "INTP_MEM_BW_MBPS=$bw_mbps"
    echo "INTP_MEM_BW_SOURCE=$source"
    echo "INTP_MEM_BW_FALLBACK=$fallback"
}

# -- BTF availability ----------------------------------------------------------
# Check if BTF (BPF Type Format) is available for eBPF CO-RE

detect_btf() {
    if [ -f /sys/kernel/btf/vmlinux ]; then
        echo "INTP_BTF_AVAILABLE=1"
    else
        echo "INTP_BTF_AVAILABLE=0"
    fi
}

# -- IMC PMU type detection ---------------------------------------------------
# V0/V0.2 need the perf_event_attr.type values of the uncore IMC PMUs. Modern
# Intel hosts expose these under:
#   /sys/devices/uncore_imc/type                          (single-channel naming)
#   /sys/devices/uncore_imc_<N>/type                      (per-channel, e.g. SPR 0..7)
#   /sys/devices/uncore_imc_free_running[_<N>]/type       (firmware-managed pseudo;
#                                                          NOT usable via perf_event_open
#                                                          the same way — must be FILTERED)
#
# On Sapphire Rapids (verified Xeon Gold 5412U, kernel 5.15):
#   uncore_imc_0..7              types 73..80   ← real, perf_event_open-friendly
#   uncore_imc_free_running_0..3 types 81..84   ← skip
#
# If we counted all 12 directories naively, downstream code that loops over
# the "channel range" would try to open types 81-84 and either fail or
# return garbage, undercounting/zeroing mbw.
#
# We emit:
#   INTP_IMC_PMU_TYPE=<min>             back-compat shortcut (= FIRST)
#   INTP_IMC_PMU_TYPE_FIRST=<min>       inclusive lower bound of usable types
#   INTP_IMC_PMU_TYPE_LAST=<max>        inclusive upper bound of usable types
#   INTP_IMC_CHANNEL_COUNT=<real>       count of usable channels (real, not pseudo)
#
# The helper / orchestrator should consume FIRST/LAST as the iteration
# range. Assumes types within the range are consecutive (true on every
# Intel platform we've observed); if not, the helper's per-type
# perf_event_open already tolerates individual failures and skips bad
# entries.

detect_imc() {
    local types=""
    local channel_count=0

    # Pattern: name must end in `_<digits>` (e.g., uncore_imc_3 / uncore_imc_11)
    # — this drops `uncore_imc_free_running` and any future firmware-managed
    # pseudo PMU directories that share the `uncore_imc_` prefix.
    local d base
    for d in /sys/devices/uncore_imc_*; do
        [ -d "$d" ] || continue
        [ -f "$d/type" ] || continue
        base="${d##*/}"                              # e.g. uncore_imc_free_running_0
        case "$base" in
            uncore_imc_[0-9]|uncore_imc_[0-9][0-9])
                : # accept
                ;;
            *)
                continue  # drop free_running / future pseudos
                ;;
        esac
        local t
        t=$(cat "$d/type" 2>/dev/null) || continue
        [ -n "$t" ] || continue
        types="$types $t"
        channel_count=$(( channel_count + 1 ))
    done

    # Fall back to single-channel naming if no per-channel dirs matched.
    if [ -z "$types" ]; then
        if [ -d /sys/devices/uncore_imc ] && [ -f /sys/devices/uncore_imc/type ]; then
            local t
            t=$(cat /sys/devices/uncore_imc/type 2>/dev/null) || t=""
            if [ -n "$t" ]; then
                types="$t"
                channel_count=1
            fi
        fi
    fi

    if [ -z "$types" ]; then
        echo "INTP_IMC_PMU_TYPE=0"
        echo "INTP_IMC_PMU_TYPE_FIRST=0"
        echo "INTP_IMC_PMU_TYPE_LAST=0"
        echo "INTP_IMC_CHANNEL_COUNT=0"
        return
    fi

    # Sort numerically; take min as FIRST and max as LAST.
    local first last
    first=$(echo "$types" | tr ' ' '\n' | grep -v '^$' | sort -n | head -1)
    last=$(echo  "$types" | tr ' ' '\n' | grep -v '^$' | sort -n | tail -1)

    echo "INTP_IMC_PMU_TYPE=$first"
    echo "INTP_IMC_PMU_TYPE_FIRST=$first"
    echo "INTP_IMC_PMU_TYPE_LAST=$last"
    echo "INTP_IMC_CHANNEL_COUNT=$channel_count"
}

# -- CMT (Cache Monitoring Technology) scale factor ---------------------------
# V0 multiplies RMID readings by a per-tick byte count to get LLC occupancy in
# bytes. The kernel exposes this via the intel_cqm PMU's format/scale file on
# kernels that still ship intel_cqm (pre-6.8). Fall back to the 2022 value with
# a flag so the launcher logs the fallback explicitly.

detect_cmt_scale() {
    local val=""

    if [ -f /sys/devices/intel_cqm/format/event ]; then
        val=$(cat /sys/devices/intel_cqm/format/event 2>/dev/null) || val=""
    fi
    if [ -z "$val" ] && [ -f /sys/bus/event_source/devices/intel_cqm/format/scale ]; then
        val=$(cat /sys/bus/event_source/devices/intel_cqm/format/scale 2>/dev/null) || val=""
    fi

    # Strip any trailing whitespace / units; only keep leading integer.
    if [ -n "$val" ]; then
        val=$(echo "$val" | grep -oE '^[0-9]+' | head -1)
    fi

    if [ -n "$val" ] && [ "$val" -gt 0 ] 2>/dev/null; then
        echo "INTP_CMT_SCALE_FACTOR=$val"
        echo "INTP_CMT_SCALE_FACTOR_FALLBACK=0"
    else
        echo "INTP_CMT_SCALE_FACTOR=49152"
        echo "INTP_CMT_SCALE_FACTOR_FALLBACK=1"
    fi
}

# -- Default block device -----------------------------------------------------
# Pick the block device backing /. Used by launchers that need a default
# target for block-IO filtering (V0 itself probes system-wide).

detect_default_block() {
    local dev=""

    if command -v findmnt >/dev/null 2>&1; then
        dev=$(findmnt -no SOURCE / 2>/dev/null) || dev=""
        # Strip /dev/ prefix and any partition suffix to get the parent disk.
        dev=${dev#/dev/}
        # For nvmeXnYpZ -> nvmeXnY ; for sdaN -> sda ; leave loop/dm-* alone.
        case "$dev" in
            nvme*p*) dev=$(echo "$dev" | sed -E 's/p[0-9]+$//') ;;
            sd[a-z]*[0-9]) dev=$(echo "$dev" | sed -E 's/[0-9]+$//') ;;
        esac
    fi

    if [ -z "$dev" ]; then
        # Fallback: first non-loop, non-ram block device.
        local b
        for b in /sys/block/*/; do
            local name
            name=$(basename "$b")
            case "$name" in
                loop*|ram*|sr*) continue ;;
            esac
            dev="$name"
            break
        done
    fi

    echo "INTP_DEFAULT_BLOCK_DEV=${dev:-sda}"
}

# -- Main output ---------------------------------------------------------------

echo "# IntP hardware detection -- generated $(date -Iseconds)"
echo "# Eval this output: eval \$(./intp-detect.sh)"
echo ""

detect_nic
detect_llc
detect_rdt
detect_cpu_vendor
detect_sockets
detect_memory_bw
detect_btf
detect_imc
detect_cmt_scale
detect_default_block

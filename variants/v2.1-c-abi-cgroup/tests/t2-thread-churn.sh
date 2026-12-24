#!/usr/bin/env bash
# T2 (C38, D42, D45): a value of v2.1's schedlat and psp is right, or it is not there.
#
# /proc has nothing of a thread that has ended, so a sample in which such
# threads used more than 5 % of the CPU time of the target has no value. Four
# workers share one CPU here: three of them wait at any time, and schedlat has
# to read 3 / online CPUs, or a bit more when others use that CPU too. psp has to
# read at least what it does for workers that never end. The workers have three
# lives, each case on a CPU of its own:
#
#   as long as the test   a value in every sample, and no message
#   T2_LONG_MS            no value in the samples in which workers ended, and a
#                         value in the others. Not a whole number of seconds, or
#                         they would always end at the same point of a sample.
#   T2_CHURN_MS           no value at all, and one message that says why
#
# Until D42 every sample had a value. In the second case it was too low when
# workers ended, and in the third one a tenth of the right one or less.
#
#   tests/t2-thread-churn.sh   T2_SECS=20 T2_THREADS=4 T2_CPUS="0 1 2"
#                              T2_LONG_MS=3300 T2_CHURN_MS=100
#   INTP_V33_BIN=/path/intp-ebpf-core-cgroup   (root) -> v3.3, which sees every
#       thread, samples the same cgroups and has to read the same schedlat in
#       all three cases.
set -euo pipefail
. "$(dirname "$0")/lib-portable.sh"

SECS=${T2_SECS:-20}
NTHR=${T2_THREADS:-4}
read -r -a CPU <<<"${T2_CPUS:-0 1 2}"
LIFE=(0 "${T2_LONG_MS:-3300}" "${T2_CHURN_MS:-100}")
build_helper

for i in 0 1 2; do
    read -r PID CG < <(spawn_in_cgroup "t2-${LIFE[i]}" taskset -c "${CPU[i]}" \
                       "$MT_SPIN" "$NTHR" $((SECS + 10)) "${LIFE[i]}")
    note "mt_spin pid=$PID threads=$NTHR life=${LIFE[i]}ms cpu=${CPU[i]} cgroup=$CG"
    for tgt in cg pid; do
        if [ $tgt = cg ]; then args=(--cgroup "$CG"); else args=(--pids "$PID"); fi
        "$NEW_BIN" "${args[@]}" --portable-metrics --interval 1 --duration "$SECS" \
            --output json >"$WORK/$tgt-${LIFE[i]}.json" 2>"$WORK/$tgt-${LIFE[i]}.err" &
    done
    if [ -n "$V33_BIN" ] && [ "$(id -u)" = 0 ]; then
        "$V33_BIN" --cgroup "$CG" --portable-metrics --interval 1 --duration "$SECS" \
            --output json >"$WORK/v33-${LIFE[i]}.json" 2>"$WORK/v33-${LIFE[i]}.err" &
    fi
done
wait

python3 - "$WORK" "$NTHR" "${LIFE[@]}" <<'EOF'
import json, os, re, statistics, sys
work, threads, lives = sys.argv[1], int(sys.argv[2]), sys.argv[3:]
expected = {"schedlat": 100 * (threads - 1) / os.cpu_count()}
most = {"schedlat": 100 * threads / os.cpu_count()}     # all of them wait
rc = 0


def fail(text):
    global rc
    print(f"FAIL: {text}")
    rc = 1


def read(name, metric):
    """The values after the first sample, None where there is none."""
    # v3.3 prints a value that it does not have as a bare nan, which is not JSON.
    rows = [json.loads(re.sub(r"(?<=:)-?nan\b", "null", line))
            for line in open(f"{work}/{name}.json") if line.startswith("{")]
    values = [r[metric]["v"] if isinstance(r[metric], dict) else r[metric] for r in rows]
    return values[1:]


for n, life in enumerate(lives):
    label = ("as long as the test", f"{life} ms", f"{life} ms")[n]
    for tgt in ("cg", "pid"):
        said = open(f"{work}/{tgt}-{life}.err").read().count("threads of the target ended, joined or left")
        if said != (n > 0):
            fail(f"{tgt}, life {label}: {said} messages")
        for metric in ("schedlat", "psp"):
            values = read(f"{tgt}-{life}", metric)
            there = [v for v in values if v is not None]
            if metric == "psp" and n == 0 and there:
                expected[metric] = statistics.median(there)
                most[metric] = 10 * expected[metric]
            want = expected.get(metric, float("nan"))
            print(f"{tgt:3} {metric:8} life {label:19} {len(there):2} of {len(values)} samples have a value"
                  + (f", {min(there):.2f} to {max(there):.2f} (expected {want:.2f})" if there else ""))
            if len(values) < 3:
                fail(f"only {len(values)} samples")
            if n == 0 and len(there) < len(values):
                fail("a sample has no value, and no thread has ended")
            if n == 1 and not len(values) / 3 <= len(there) < len(values):
                fail("the samples without a value are not those in which workers ended")
            if n == 2 and there:
                fail("a value, and most of the threads were not seen")
            wrong = [v for v in there if not 0.85 * want <= v <= 1.01 * most[metric]]
            if wrong:
                fail(f"too far from the expected value: {wrong}")
    if os.path.exists(f"{work}/v33-{life}.json"):
        v = statistics.median(read(f"v33-{life}", "schedlat"))
        print(f"v3.3 schedlat life {label:19} median {v:.2f} (expected {expected['schedlat']:.2f})")
        if not 0.85 * expected["schedlat"] <= v <= 1.01 * most["schedlat"]:
            fail("v3.3 is too far from the expected value")
print("T2: OK" if rc == 0 else "T2: FAILED")
sys.exit(rc)
EOF

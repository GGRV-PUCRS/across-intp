# shellcheck shell=bash
# clock.sh -- to be sourced: the processor in the mode of the harness.
#
# The harness sets the CPU frequency governor to `performance` for its runs. A test
# of this directory does the same with clock_on, and puts the old governors back with
# clock_off. INTP_BENCH_SET_CPU_GOVERNOR=0 leaves them alone, as in the harness.
GOVERNORS=()
clock_on() {
	local f first=/sys/devices/system/cpu/cpu0/cpufreq/scaling_governor
	if [ "${INTP_BENCH_SET_CPU_GOVERNOR:-1}" = 1 ]; then
		for f in /sys/devices/system/cpu/cpu[0-9]*/cpufreq/scaling_governor; do
			[ -f "$f" ] || continue
			GOVERNORS+=("$f=$(cat "$f")")
			echo performance >"$f" || :
		done
	fi
	echo "CPU frequency governor $(cat $first 2>/dev/null || echo unknown)${GOVERNORS[0]:+, before ${GOVERNORS[0]##*=}}"
}
clock_off() {
	local g
	for g in "${GOVERNORS[@]}"; do echo "${g##*=}" >"${g%=*}" || :; done
	GOVERNORS=()
}

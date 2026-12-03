#!/bin/sh
# mm-baseline: the engine's cost and behaviour on a live router, measured the same way before and after the core split
# (r34.2, docs/ALPHA2-PLAN.md: «baseline RSS/CPU/mmcli», with the owner's additions: connect time, recovery, AT retries).
#
#   sh mm-baseline.sh measure <label> [minutes]      a sample every 30 s for <minutes> (60): the engine's RSS, its CPU,
#                                                    ModemManager calls and AT jobs a minute, timed-out AT jobs, recoveries,
#                                                    USB resets, rpcd's RSS. Run it twice: «idle» (no page open) and
#                                                    «page» (a modem's page left open in a browser)
#   sh mm-baseline.sh connect <device_id> --yes      the modem's interface down and up through the engine: seconds to a
#                                                    connected session with an address (three times, the median)
#   sh mm-baseline.sh radio <device_id> --yes        a soft radio restart (recover radio): seconds until online again
#   sh mm-baseline.sh compare <before.json> <after.json>
#                                                    the plan's tolerances: RSS at most +10 % and not growing, CPU and the
#                                                    call rates within 20 %, connect and recovery at most 20 % slower
#
# The results: /tmp/mm-baseline-<label|kind>-<time>.json (keep the «before» ones off the router: /tmp goes at a reboot).
# Read only except connect and radio, which take that one modem's internet away for a minute and ask for --yes.
#
# Part of medvemodem; GPL-3.0-only.

set -u
R="${MM_BASELINE_ROOT:-}"				# a root prefix for /proc in tests
EVERY="${MM_BASELINE_EVERY:-30}"
STEP="${MM_BASELINE_STEP:-2}"
WAIT="${MM_BASELINE_WAIT:-180}"
PAUSE="${MM_BASELINE_PAUSE:-1}"			# 0 in tests: the pauses between the tries
OUTDIR="${MM_BASELINE_OUT:-/tmp}"
STAMP=$(date +%Y%m%d-%H%M%S)

jget() { printf '%s' "$1" | jsonfilter -e "$2" 2>/dev/null; }
call() { if [ -n "${2:-}" ]; then ubus call medvemodem "$1" "$2"; else ubus call medvemodem "$1"; fi 2>/dev/null; }
say() { printf '%s\n' "$*"; }

pid_of() {
	for d in "$R"/proc/[0-9]*; do
		[ "$(cat "$d/comm" 2>/dev/null)" = "$1" ] && { echo "${d##*/}"; return 0; }
	done
	return 1
}
rss_kb() { awk '/^VmRSS:/ { print $2 }' "$R/proc/$1/status" 2>/dev/null; }
# utime + stime of a process, in clock ticks
ticks() { awk '{ print $14 + $15 }' "$R/proc/$1/stat" 2>/dev/null; }
hz() { getconf CLK_TCK 2>/dev/null || echo 100; }

measure() {
	label=$1 minutes=${2:-60}
	out="$OUTDIR/mm-baseline-$label-$STAMP.json"
	pid=$(pid_of medvemodemd) || { say "medvemodemd is not running"; exit 1; }
	n=${MM_BASELINE_SAMPLES:-$((minutes * 60 / EVERY))}; [ "$n" -ge 2 ] || n=2
	s0=$(call status); t0=$(date +%s); k0=$(ticks "$pid")
	r0=$(rss_kb "$pid"); rmax=$r0; rlast=$r0
	rp=$(pid_of rpcd); rp0=$( [ -n "$rp" ] && rss_kb "$rp" || echo 0); rpmax=$rp0
	say "== $label: $minutes min, a sample every $EVERY s (medvemodemd pid $pid, RSS ${r0} kB)"
	i=0
	while [ $i -lt $n ]; do
		sleep "$EVERY"; i=$((i + 1))
		[ -d "$R/proc/$pid" ] || { say "   medvemodemd restarted during the run: not a measurement"; exit 1; }
		rlast=$(rss_kb "$pid"); [ "${rlast:-0}" -gt "$rmax" ] && rmax=$rlast
		[ -n "$rp" ] && { v=$(rss_kb "$rp"); [ "${v:-0}" -gt "$rpmax" ] && rpmax=$v; }
		say "   $(date +%H:%M:%S)  RSS ${rlast} kB"
	done
	s1=$(call status); t1=$(date +%s); k1=$(ticks "$pid")
	secs=$((t1 - t0)); [ "$secs" -gt 0 ] || secs=1
	d() { x=$(jget "$s1" "$1"); y=$(jget "$s0" "$1"); echo $(( ${x:-0} - ${y:-0} )); }
	mm=$(d '@.load.modemmanager.runs'); at=$(d '@.load.at.jobs'); atk=$(d '@.load.at.killed')
	rec=$(d '@.load.recoveries'); usb=$(d '@.load.usb.resets')
	cpu=$(awk -v k="$((k1 - k0))" -v h="$(hz)" -v s="$secs" 'BEGIN { printf "%.2f", 100 * k / h / s }')
	per() { awk -v a="$1" -v s="$secs" 'BEGIN { printf "%.2f", a * 60 / s }'; }
	modems=$(jget "$(call devices)" '@.devices[*].device_id' | wc -l)
	cat >"$out" <<J
{"kind":"measure","label":"$label","version":"$(jget "$s1" '@.version')","at":"$STAMP","seconds":$secs,"modems":$modems,
"rss_kb":{"start":$r0,"end":$rlast,"max":$rmax},"rpcd_rss_kb":{"start":$rp0,"max":$rpmax},"cpu_percent":$cpu,
"mmcli_per_min":$(per "$mm"),"at_jobs_per_min":$(per "$at"),"at_timed_out":$atk,"recoveries":$rec,"usb_resets":$usb}
J
	say "   RSS ${r0} -> ${rlast} kB (max ${rmax}), CPU ${cpu} %, mmcli $(per "$mm")/min, AT jobs $(per "$at")/min,"
	say "   AT timed out $atk, recoveries $rec, USB resets $usb, rpcd max ${rpmax} kB"
	say "   saved: $out"
}

online() { [ "$(jget "$(call device "{\"id\":\"$1\"}")" '@.session.state')" = connected ]; }

# seconds until the modem is connected again, or empty after WAIT
until_online() {
	t0=$(date +%s)
	while :; do
		sleep "$STEP"
		online "$1" && { echo $(($(date +%s) - t0)); return 0; }
		[ $(($(date +%s) - t0)) -ge "$WAIT" ] && return 1
	done
}

median3() { printf '%s\n' "$@" | sort -n | sed -n 2p; }

connect_run() {
	id=$1 out="$OUTDIR/mm-baseline-connect-$STAMP.json" times=""
	online "$id" || { say "$id is not connected: nothing started"; exit 1; }
	for k in 1 2 3; do
		call connect "{\"id\":\"$id\",\"up\":false,\"who\":\"mm-baseline\"}" >/dev/null
		[ "$PAUSE" = 0 ] || sleep 5
		call connect "{\"id\":\"$id\",\"up\":true,\"who\":\"mm-baseline\"}" >/dev/null
		s=$(until_online "$id") || { say "   try $k: not connected within $WAIT s"; exit 1; }
		say "   try $k: connected after ${s} s"
		times="$times $s"
		[ "$PAUSE" = 0 ] || sleep 10
	done
	m=$(median3 $times)
	echo "{\"kind\":\"connect\",\"device\":\"$id\",\"at\":\"$STAMP\",\"seconds\":[$(echo $times | tr ' ' ',')],\"median\":$m}" >"$out"
	say "   median ${m} s; saved: $out"
}

radio_run() {
	id=$1 out="$OUTDIR/mm-baseline-radio-$STAMP.json"
	online "$id" || { say "$id is not connected: nothing started"; exit 1; }
	r=$(call recover "{\"id\":\"$id\",\"level\":\"radio\",\"reason\":\"user_requested\",\"wait\":true}")
	why=$(jget "$r" '@.refused')
	[ -z "$why" ] || { say "   refused: $why"; exit 1; }
	s=$(until_online "$id") || { say "   not online within $WAIT s"; exit 1; }
	echo "{\"kind\":\"radio\",\"device\":\"$id\",\"at\":\"$STAMP\",\"seconds\":$s}" >"$out"
	say "   online again after ${s} s; saved: $out"
}

compare() {
	a=$(cat "$1") b=$(cat "$2") fails=0
	kind=$(jget "$a" '@.kind')
	[ "$kind" = "$(jget "$b" '@.kind')" ] || { say "not the same kind of result"; exit 2; }
	check() {	# name, before, after, allowed ratio (1.10 = +10 %), «lower» or «higher» is worse
		v=$(awk -v x="$2" -v y="$3" -v r="$4" 'BEGIN { if (x <= 0) { print (y <= 0 ? "ok" : "new"); exit }
			q = y / x; printf "%s %.2f", (q <= r ? "ok" : "FAIL"), q }')
		say "   $1: $2 -> $3 ($v)"
		case "$v" in FAIL*) fails=$((fails + 1)) ;; esac
	}
	case "$kind" in
	measure)
		[ "$(jget "$a" '@.modems')" = "$(jget "$b" '@.modems')" ] || say "   warn: not the same number of modems"
		check "RSS at the end, kB" "$(jget "$a" '@.rss_kb.end')" "$(jget "$b" '@.rss_kb.end')" 1.10
		check "RSS max, kB" "$(jget "$a" '@.rss_kb.max')" "$(jget "$b" '@.rss_kb.max')" 1.10
		growth=$(( $(jget "$b" '@.rss_kb.end') - $(jget "$b" '@.rss_kb.start') ))
		[ "$growth" -le 512 ] && say "   RSS growth over the run: ${growth} kB (ok)" ||
			{ say "   RSS growth over the run: ${growth} kB (FAIL: more than 512 kB)"; fails=$((fails + 1)); }
		check "CPU %" "$(jget "$a" '@.cpu_percent')" "$(jget "$b" '@.cpu_percent')" 1.20
		check "mmcli a minute" "$(jget "$a" '@.mmcli_per_min')" "$(jget "$b" '@.mmcli_per_min')" 1.20
		check "AT jobs a minute" "$(jget "$a" '@.at_jobs_per_min')" "$(jget "$b" '@.at_jobs_per_min')" 1.20
		;;
	connect) check "connect, median s" "$(jget "$a" '@.median')" "$(jget "$b" '@.median')" 1.20 ;;
	radio) check "radio restart, s" "$(jget "$a" '@.seconds')" "$(jget "$b" '@.seconds')" 1.20 ;;
	esac
	say "$fails out of tolerance"
	exit "$fails"
}

case "${1:-}" in
measure) [ -n "${2:-}" ] || { echo "usage: sh $0 measure <label> [minutes]" >&2; exit 2; }; measure "$2" "${3:-60}" ;;
connect|radio)
	[ -n "${2:-}" ] || { echo "usage: sh $0 $1 <device_id> --yes" >&2; exit 2; }
	case " $* " in *" --yes "*) ;; *) echo "$1 takes the internet of $2 away for a minute: add --yes" >&2; exit 2 ;; esac
	if [ "$1" = connect ]; then connect_run "$2"; else radio_run "$2"; fi ;;
compare) [ -f "${2:-}" ] && [ -f "${3:-}" ] || { echo "usage: sh $0 compare <before.json> <after.json>" >&2; exit 2; }; compare "$2" "$3" ;;
*) sed -n '2,24p' "$0" | sed 's/^# \{0,1\}//'; exit 2 ;;
esac

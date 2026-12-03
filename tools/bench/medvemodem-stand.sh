#!/bin/sh
# medvemodem stand: a long look at a live router, the way an owner leaves it running.
#
#   medvemodem-stand.sh ro
#       read only: every read the pages make (status, devices, uplink, and per modem device, metrics,
#       signal_history, events, sms_list peek) answers valid JSON in time
#   medvemodem-stand.sh soak <minutes>
#       a sample every 30 s while a LuCI page is left open: memory, processes, zombies, the RSS of the engine,
#       rpcd and the bot, /tmp, each modem interface's uptime, the default routes, and the engine's events.
#       A flap, a zombie seen twice, a recovery step or an interface repair is a failure; growth is a warning
#   medvemodem-stand.sh whitelist <netdev>[=style][,<netdev>[=style]...] <minutes> --yes [--block] [--dns strict]
#       an operator that lets only a few Russian sites and DNS through, on the named devices only: a temporary
#       nftables table of its own (inet mmstand), removed at the end, on Ctrl-C, and by a timer of its own even if
#       this shell dies. The engine must call each limited and take no step: no recovery, no repair; only their own
#       routes may go behind a link with the whole internet (the failover rule), no other route moves.
#       style: drop (silence), reset (as a real operator's DPI: TCP reset, the rest refused with ICMP, within
#       milliseconds; the bench 2026-10-27), block (everything dropped, DNS too: the engine must notice). --block
#       makes every device block. Let through: ya.ru, yandex.ru, ozon.ru, max.ru and the engine's own restricted
#       targets (core.reach_restricted). DNS: any server, or with --dns strict only the device's operator servers,
#       Yandex's and the ones that answer under the whitelists of the Belgorod region (the owner, 2026-11-25); then
#       the engine's DNS check (medvemodem dns-check) must find exactly those answering
#   medvemodem-stand.sh scenarios <minutes> --yes [--style drop|reset] [--dns strict]
#       the whitelist on every connected modem in turn, then on all of them at once, <minutes> a phase (style reset
#       by default); then the release: every modem back to «ok» within <minutes>. A report per phase. With the
#       whitelist mode on (podkop-exp 0.8 or forkop 2, spec 44), the main channel's phase must switch it on (a phase
#       longer than its hold_s, 60 s by default) and the release off again (after clear_s, 180 s); podkop's and forkop's
#       settings must be as before
#   medvemodem-stand.sh radio <device_id> --yes
#       destructive, one modem (r34.1; a colleague's stand test does the same): only when it is online (connected, its
#       check ok or limited), through the engine's own calls as the page makes them: one LTE band it is not on taken
#       off (radio_set), online again; the bands as they were, online again and read back the same; a soft radio
#       restart (recover radio), online again. A step that leaves it offline for MM_STAND_RADIO_WAIT s (180) fails
#
# Every mode compares `uci show` of network, firewall and medvemodem before and after. Output: /tmp/mm-stand-<time>/
# (report.txt, samples.tsv); the exit status is the number of failures. Run it on the router (ssh), from LAN or
# Wi-Fi: whitelist takes the internet of <netdev> away for its minutes.
#
# Part of medvemodem; GPL-3.0-only.

set -u

R="${MM_STAND_ROOT:-}"				# a root prefix for /proc and /tmp in tests; empty on the router
EVERY="${MM_STAND_EVERY:-30}"
OUT="${MM_STAND_OUT:-/tmp}/mm-stand-$(date +%Y%m%d-%H%M%S)"
TABLE=mmstand
# the DNS servers that answer under operators' whitelists (dnscheck.list «answers»): Yandex's, and the Belgorod region's
WL_DNS="77.88.8.8 77.88.8.1 188.0.190.35 217.18.135.118 81.200.149.162 95.167.26.10"
DNS_STRICT=0
GRACE="${MM_STAND_GRACE:-300}"		# the table's own timer: this much after the run's end
# the engine's events that mean it acted on a modem; under a working network none of them should come
RISKY="recovery-start iface-repair ifup interface-retry mm-kick usb-config modeswitch-run hostfix-start"
FAILS=0
WARNS=0

say() { printf '%s\n' "$*"; printf '%s\n' "$*" >>"$OUT/report.txt"; }
step() { say "== $*"; }
ok() { say "   ok   $*"; }
bad() { say "   FAIL $*"; FAILS=$((FAILS + 1)); }
warn() { say "   warn $*"; WARNS=$((WARNS + 1)); }
note() { say "   ..   $*"; }

jget() { printf '%s' "$1" | jsonfilter -e "$2" 2>/dev/null; }

ids() { jget "$(ubus call medvemodem devices 2>/dev/null)" '@.devices[*].device_id'; }

# podkop's and forkop's too: the whitelist mode changes them and must give back exactly what it changed
configs() { for c in network firewall medvemodem podkop podkop-plus forkop; do uci -q show "$c"; done 2>/dev/null; }

unchanged() {
	configs >"$OUT/uci-after.txt"
	if cmp -s "$OUT/uci-before.txt" "$OUT/uci-after.txt"; then
		ok "network, firewall and medvemodem are as they were"
	else
		diff -u "$OUT/uci-before.txt" "$OUT/uci-after.txt" >"$OUT/uci.diff" 2>&1
		bad "the configuration changed during the run (uci.diff)"
	fi
}

# one call: valid JSON, and in time (5 s: a page's rpc gives about 20)
timed() {
	what=$1; shift
	t0=$(date +%s)
	out=$(ubus call medvemodem "$@" 2>&1)
	rc=$?
	dt=$(( $(date +%s) - t0 ))
	if [ "$rc" != 0 ]; then bad "$what: ubus exit $rc: $(printf '%s' "$out" | head -c 160)"; return; fi
	if ! printf '%s' "$out" | jsonfilter -e '@' >/dev/null 2>&1; then bad "$what: not JSON"; return; fi
	if [ "$dt" -gt 5 ]; then warn "$what: slow, ${dt} s"; else ok "$what"; fi
}

ro() {
	step "read only, as the pages read"
	for m in status devices uplink; do timed "$m" "$m"; done
	for id in $(ids); do
		a="{\"id\":\"$id\"}"
		timed "$id device" device "$a"
		timed "$id metrics" metrics "$a"
		timed "$id signal_history" signal_history "$a"
		timed "$id events" events "$a"
		timed "$id sms_list (peek)" sms_list "{\"id\":\"$id\",\"peek\":true}"
	done
}

# the modem interfaces, from the engine's view
ifaces() {
	devs=$(ubus call medvemodem devices 2>/dev/null)
	i=0
	while id=$(jget "$devs" "@.devices[$i].device_id") && [ -n "$id" ]; do
		f=$(jget "$devs" "@.devices[$i].connection.interface")
		[ -n "$f" ] && printf '%s\n' "$f"
		i=$((i + 1))
	done
}

# the risky events since $1 (unix time), counted by their time: a count of the journal's window missed new ones once
# the window was full (HANDOFF 200 item 17); with no $1, the kinds one a line
risky_since() {
	n=0
	for id in $(ids); do
		ev=$(ubus call medvemodem events "{\"id\":\"$id\"}" 2>/dev/null)
		i=0
		while k=$(jget "$ev" "@.events[$i].kind") && [ -n "$k" ]; do
			t=$(jget "$ev" "@.events[$i].t")
			i=$((i + 1))
			[ "${t:-0}" -ge "${1:-0}" ] 2>/dev/null || continue
			case " $RISKY " in *" $k "*) n=$((n + 1)); [ -n "${2:-}" ] && printf '%s\n' "$k" ;; esac
		done
	done
	[ -n "${2:-}" ] || printf '%s' "$n"
}

# the RSS (kB) of the process named $1 whose command line has $2 too: several ucode processes run (rpcd's plugins, the
# bot), the bot is the one asked for (HANDOFF 200 item 17)
rss_of() {
	for p in "$R"/proc/[0-9]*; do
		[ "$(cat "$p/comm" 2>/dev/null)" = "$1" ] || continue
		[ -z "${2:-}" ] || tr '\0' ' ' <"$p/cmdline" 2>/dev/null | grep -q -- "$2" || continue
		sed -n 's/^VmRSS:[[:space:]]*\([0-9]*\).*/\1/p' "$p/status" 2>/dev/null
		return
	done
	printf 0
}

# one line of samples.tsv
sample() {
	mem=$(sed -n 's/^MemAvailable:[[:space:]]*\([0-9]*\).*/\1/p' "$R/proc/meminfo")
	procs=0; zomb=0
	for p in "$R"/proc/[0-9]*; do
		[ -f "$p/status" ] || continue
		procs=$((procs + 1))
		grep -q '^State:[[:space:]]*Z' "$p/status" 2>/dev/null && zomb=$((zomb + 1))
	done
	tmp=$(du -sk "$R/tmp" 2>/dev/null | cut -f1)
	up=""
	for f in $(ifaces); do up="$up$f=$(jget "$(ifstatus "$f" 2>/dev/null)" '@.uptime'),"; done
	route=$(ip route show default 2>/dev/null | sort | tr '\n' ';' | tr '\t' ' ')
	net=$(jget "$(ubus call medvemodem uplink 2>/dev/null)" '@.internet')
	wl=$(jget "$(ubus call medvemodem wlmode 2>/dev/null)" '@.wlmode.on' | tr 'A-Z' 'a-z')
	printf '%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\n' "$(date +%s)" "${mem:-0}" "$procs" "$zomb" \
		"$(rss_of medvemodemd)" "$(rss_of rpcd)" "$(rss_of ucode medvemodem-bot)" "${tmp:-0}" "${up:-none}" "${route:-none}" \
		"${net:-none}" "${wl:-none}" >>"$OUT/samples.tsv"
}

watch_for() {
	n=${MM_STAND_SAMPLES:-$(( $1 * 60 / EVERY ))}; [ "$n" -lt 2 ] && n=2
	i=0
	while [ "$i" -lt "$n" ]; do
		sample
		i=$((i + 1))
		[ "$i" -lt "$n" ] && sleep "$EVERY"
	done
}

# column $1 of the first and the last sample
col() { awk -F'\t' -v c="$1" -v w="$2" 'NR == 1 { a = $c } { b = $c } END { print (w == "first" ? a : b) }' "$OUT/samples.tsv"; }

judge() {
	step "verdict over $(wc -l <"$OUT/samples.tsv") samples"
	d=$(( $(col 2 first) - $(col 2 last) ))
	if [ "$d" -gt 8192 ]; then warn "available memory fell by ${d} kB"; else ok "memory (${d} kB less available)"; fi
	d=$(( $(col 3 last) - $(col 3 first) ))
	if [ "$d" -gt 15 ]; then warn "${d} more processes"; else ok "processes (${d})"; fi
	if awk -F'\t' 'p > 0 && $4 > 0 { z = 1 } { p = $4 } END { exit !z }' "$OUT/samples.tsv"; then
		bad "zombies in two samples running"
	else
		ok "no zombie stays"
	fi
	for c in 5:medvemodemd 6:rpcd 7:the-bot; do
		d=$(( $(col "${c%%:*}" last) - $(col "${c%%:*}" first) ))
		if [ "$d" -gt 2048 ]; then warn "${c#*:} grew by ${d} kB"; else ok "${c#*:} (${d} kB)"; fi
	done
	d=$(( $(col 8 last) - $(col 8 first) ))
	if [ "$d" -gt 4096 ]; then warn "/tmp grew by ${d} kB"; else ok "/tmp (${d} kB)"; fi
	# an interface whose uptime went down was brought down and up again
	if awk -F'\t' '{ n = split($9, kv, ","); for (i = 1; i <= n; i++) { split(kv[i], p, "="); if (p[1] != "" && (p[1] in u) && p[2] + 0 < u[p[1]] + 0) f = f " " p[1]; u[p[1]] = p[2] } }
		END { if (f != "") { print f; exit 0 } exit 1 }' "$OUT/samples.tsv" >"$OUT/flaps.txt"; then
		bad "an interface went down and up:$(cat "$OUT/flaps.txt")"
	else
		ok "no modem interface flapped"
	fi
	# under a white list the link itself goes behind a link with the whole internet: the owner's failover rule
	# (failover.c held(), 2026-10-27: «a whitelisted T99 kept the traffic beside a free T77»), and back after it; any
	# other route moved is a failure (the live stand, 2026-11-03: wwan1 120 -> 10120 was this rule, not a fault)
	if [ "$1" = whitelist ]; then
		others() { r=$1; for d in $DEVS; do r=$(printf '%s' "$r" | tr ';' '\n' | grep -v " dev $d " | tr '\n' ';'); done; printf '%s' "$r"; }
		if [ "$(others "$(col 10 first)")" != "$(others "$(col 10 last)")" ]; then
			bad "the default routes of other links changed"
		elif [ "$(col 10 first)" != "$(col 10 last)" ]; then
			ok "$(echo $DEVS | sed 's/ /, /g') went behind the links with the whole internet (the failover rule for a white-listed link); the others stayed"
		else
			ok "the default routes stayed"
		fi
	elif [ "$(col 10 first)" != "$(col 10 last)" ]; then
		warn "the default routes changed"
	else
		ok "the default routes stayed"
	fi
	nets=$(awk -F'\t' '$11 != "" && !s[$11]++ { printf "%s%s", (n++ ? ", " : ""), $11 }' "$OUT/samples.tsv")
	[ -n "$nets" ] && note "the router's internet as the engine said it: $nets"
	after=$(risky_since "$START")
	if [ "$after" -gt 0 ]; then
		bad "the engine acted $after time(s): $(risky_since "$START" kinds | sort | uniq -c | tr '\n' ' ')"
	else
		ok "the engine took no recovery step"
	fi
}

# the table: per device (DEVS, its style STYLE_<n>, its DNS set DNS_<n>) the DNS and the list through, the rest by style
nft_rules() {
	ok_set=$1
	printf 'table inet %s {\n' "$TABLE"
	[ -n "$ok_set" ] && printf '\tset ok { type ipv4_addr; elements = { %s } }\n' "$ok_set"
	n=0
	for d in $DEVS; do
		n=$((n + 1)); eval "dns=\${DNS_$n:-}"
		[ -n "$dns" ] && printf '\tset dns%d { type ipv4_addr; elements = { %s } }\n' "$n" "$dns"
	done
	for ch in output forward; do
		printf '\tchain %s { type filter hook %s priority -5; policy accept;\n' "$ch" "$ch"
		n=0
		for d in $DEVS; do
			n=$((n + 1)); eval "st=\$STYLE_$n dns=\${DNS_$n:-}"
			if [ "$st" != block ]; then
				if [ -n "$dns" ]; then
					printf '\t\toifname "%s" ip daddr @dns%d udp dport 53 accept\n\t\toifname "%s" ip daddr @dns%d tcp dport 53 accept\n' "$d" "$n" "$d" "$n"
				else
					printf '\t\toifname "%s" udp dport 53 accept\n\t\toifname "%s" tcp dport 53 accept\n' "$d" "$d"
				fi
				[ -n "$ok_set" ] && printf '\t\toifname "%s" ip daddr @ok accept\n' "$d"
			fi
			if [ "$st" = reset ]; then
				printf '\t\toifname "%s" meta l4proto tcp counter reject with tcp reset\n\t\toifname "%s" counter reject\n' "$d" "$d"
			else
				printf '\t\toifname "%s" counter drop\n' "$d"
			fi
		done
		printf '\t}\n'
	done
	printf '}\n'
}

# the table goes by itself after $1 seconds, whatever happens to this shell
self_removing() {
	( trap '' HUP; sleep "$1"; nft delete table inet "$2" 2>/dev/null ) </dev/null >/dev/null 2>&1 &
}

# an IPv4 address, nothing else (what goes into the table)
is_ip4() { printf '%s\n' "$1" | grep -Eqx '([0-9]{1,3}\.){3}[0-9]{1,3}'; }

# the list let through: the sites a whitelist keeps and the engine's own restricted targets (else it would call the link
# dead for the test's sake), one of each
allowed_ips() {
	all=""
	for h in ya.ru yandex.ru ozon.ru max.ru; do
		all="$all $(nslookup "$h" 2>/dev/null | sed -n 's/^Address[^:]*: *\([0-9.]*\)$/\1/p' | grep -v '^127\.')"
	done
	rr=$(uci -q get medvemodem.core.reach_restricted 2>/dev/null)
	[ -n "$rr" ] || rr="77.88.55.242:443 87.240.132.72:443"
	for t in $rr; do all="$all ${t%%:*}"; done
	out=""
	for a in $all; do
		is_ip4 "$a" || continue
		case " $out " in *" $a "*) continue ;; esac
		out="$out $a"
	done
	printf '%s' "$out" | sed 's/^ //; s/ /, /g'
}

# the operator's DNS servers of the interface on device $1 (the engine's devices, then ifstatus)
operator_dns() {
	for id in $(ids); do
		dv=$(ubus call medvemodem device "{\"id\":\"$id\"}" 2>/dev/null)
		[ "$(jget "$dv" '@.uplink.device')" = "$1" ] || continue
		f=$(jget "$dv" '@.connection.interface')
		[ -n "$f" ] && jget "$(ifstatus "$f" 2>/dev/null)" '@["dns-server"][*]'
	done
}

# the engine's word on device $1: its reach level
level_of() {
	for id in $(ids); do
		dv=$(ubus call medvemodem device "{\"id\":\"$id\"}" 2>/dev/null)
		[ "$(jget "$dv" '@.uplink.device')" = "$1" ] && jget "$dv" '@.uplink.reach.level'
	done
}

# with --dns strict: the engine's DNS check through $1 must find exactly the servers let through answering
dns_verdict() {
	d=$1 n=$2
	cli=$(command -v medvemodem 2>/dev/null) || { warn "$d: no medvemodem CLI, the DNS check skipped"; return; }
	j=$("$cli" dns-check "$d" 2>/dev/null)
	eval "allow=\" \${DNS_$n:-} \""
	allow=$(printf '%s' "$allow" | tr ',' ' ')
	i=0 answered="" leaked="" silent=""
	while a=$(jget "$j" "@.whitelist_dns[$i].address") && [ -n "$a" ]; do
		st=$(jget "$j" "@.whitelist_dns[$i].state"); i=$((i + 1))
		case " $allow " in
			*" ${a%%:*} "*) [ "$st" = ok ] && answered="$answered ${a%%:*}" || silent="$silent ${a%%:*}" ;;
			*) [ "$st" = ok ] && leaked="$leaked ${a%%:*}" ;;
		esac
	done
	if [ "$i" = 0 ]; then
		warn "$d: the DNS check said nothing of the whitelist servers (an old engine, or the router answers DNS itself)"
	elif [ -n "$leaked" ]; then
		bad "$d: the DNS check found servers answering that the table stops:$leaked"
	else
		ok "$d: the DNS check found answering:${answered:- none}"
		[ -n "$silent" ] && warn "$d: let through but silent:$silent"
	fi
}

# the whitelist mode (podkop-exp 0.8, forkop 2; spec 44): with the main channel under the list it must switch on within
# the phase (after its hold_s), the other phases leave it as it was
wl_verdict() {
	w=$(ubus call medvemodem wlmode 2>/dev/null)
	[ "$(jget "$w" '@.wlmode.enabled' | tr 'A-Z' 'a-z')" = true ] || return 0
	mgr=$(uci -q get medvemodem.wlmode.manager 2>/dev/null)
	hold=$(uci -q get medvemodem.wlmode.hold_s 2>/dev/null); case "$hold" in ''|*[!0-9]*) hold=60 ;; esac
	main=0 n=0
	for d in $DEVS; do n=$((n + 1)); eval "st=\$STYLE_$n"; [ "$d" = "$1" ] && [ "$st" != block ] && main=1; done
	seen=$(awk -F'\t' '$12 == "true" { print "on"; exit }' "$OUT/samples.tsv")
	if [ "$main" = 1 ]; then
		if [ -n "$seen" ]; then
			ok "the whitelist mode switched on (${mgr:-manager}, server $(jget "$w" '@.wlmode.label' || jget "$w" '@.wlmode.server'))"
		elif [ $((MIN * 60)) -le "$hold" ]; then
			warn "the whitelist mode waits $hold s of a limited carrier: the phase is too short to see it"
		else
			bad "the whitelist mode did not switch on with the main channel ($1) under the list (${mgr:-manager}$(jget "$w" '@.wlmode.error' | sed 's/^/: /'))"
		fi
	else
		note "the whitelist mode: ${seen:-off} (the main channel $1 not under the list)"
	fi
}

# $1 the spec «dev[=style],...», $2 minutes; sets DEVS, STYLE_n, DNS_n; one phase with its verdicts
whitelist() {
	spec=$1 MIN=$2
	command -v nft >/dev/null 2>&1 || { bad "nft is not installed"; return; }
	DEVS="" n=0
	for item in $(printf '%s' "$spec" | tr ',' ' '); do
		d=${item%%=*} st=drop
		case "$item" in *=*) st=${item#*=} ;; esac
		[ "$BLOCK" = 1 ] && st=block
		case "$st" in drop|reset|block) ;; *) bad "unknown style $st (drop, reset, block)"; return ;; esac
		printf '%s\n' "$d" | grep -Eqx '[A-Za-z0-9_.@-]{1,15}' || { bad "not a network device: $d"; return; }
		[ -d "$R/sys/class/net/$d" ] || { bad "no network device $d"; return; }
		n=$((n + 1)); DEVS="$DEVS $d"; eval "STYLE_$n=$st"
		dns=""
		if [ "$DNS_STRICT" = 1 ]; then
			for a in $(operator_dns "$d") $WL_DNS; do
				is_ip4 "$a" || continue
				case " $dns " in *" $a "*) ;; *) dns="$dns $a" ;; esac
			done
			dns=$(printf '%s' "$dns" | sed 's/^ //; s/ /, /g')
		fi
		eval "DNS_$n=\"\$dns\""
	done
	DEVS=${DEVS# }
	[ -n "$DEVS" ] || { bad "no device named"; return; }
	# the rollback first, proven on a table of its own
	step "the rollback timer"
	printf 'table inet %s_probe { }\n' "$TABLE" | nft -f - || { bad "nft refused a test table"; return; }
	self_removing 2 "${TABLE}_probe"
	sleep 4
	if nft list table inet "${TABLE}_probe" >/dev/null 2>&1; then
		nft delete table inet "${TABLE}_probe"
		bad "the rollback timer did not remove its table: not starting"
		return
	fi
	ok "a table removes itself"
	ips=$(allowed_ips)
	[ -n "$ips" ] || { bad "could not resolve the white list"; return; }
	what=""; n=0
	for d in $DEVS; do n=$((n + 1)); eval "st=\$STYLE_$n"; what="$what $d ($st)"; done
	step "only the white list on$what for $MIN min$([ "$DNS_STRICT" = 1 ] && echo ", DNS strict")"
	trap 'nft delete table inet $TABLE 2>/dev/null; exit 130' INT TERM HUP
	nft_rules "$ips" >"$OUT/table.nft"
	nft -f "$OUT/table.nft" || { bad "nft refused the table (table.nft)"; return; }
	self_removing $((MIN * 60 + GRACE)) "$TABLE"
	note "table inet $TABLE in place, removed in $MIN min (or $((MIN + GRACE / 60)) min by its timer)"
	carrier=$(jget "$(ubus call medvemodem uplink 2>/dev/null)" '@.carrier.device')
	watch_for "$MIN"
	wl_verdict "$carrier"
	n=0
	for d in $DEVS; do
		n=$((n + 1)); eval "st=\$STYLE_$n"
		[ "$DNS_STRICT" = 1 ] && [ "$st" != block ] && dns_verdict "$d" "$n"
		levels=$(level_of "$d")
		note "the engine's last word on $d: ${levels:-none}"
		if [ "$st" = block ]; then
			case "$levels" in down|limited) ok "the engine noticed ($levels): $d" ;; *) bad "the engine did not notice the drop (${levels:-no check}): $d" ;; esac
		else
			case "$levels" in limited|ok) ok "the engine did not call it down ($levels): $d" ;; *) bad "the engine called a white-listed link ${levels:-unchecked}: $d" ;; esac
		fi
	done
	nft delete table inet "$TABLE" 2>/dev/null
	trap - INT TERM HUP
	# kept beside the report, one per phase
	[ -n "${PHASE:-}" ] && mv "$OUT/table.nft" "$OUT/table-$PHASE.nft"
}

# the connected modems' devices, from the engine
modem_devs() {
	for id in $(ids); do
		dv=$(ubus call medvemodem device "{\"id\":\"$id\"}" 2>/dev/null)
		d=$(jget "$dv" '@.uplink.device')
		[ -n "$d" ] && [ -d "$R/sys/class/net/$d" ] && printf '%s\n' "$d"
	done | sort -u
}

# one phase: its samples and verdicts apart
phase() {
	PHASE=$1; shift
	say ""
	say "######## phase $PHASE"
	START=$(date +%s)
	: >"$OUT/samples.tsv"
	"$@"
	[ -s "$OUT/samples.tsv" ] && judge whitelist
	mv "$OUT/samples.tsv" "$OUT/samples-$PHASE.tsv" 2>/dev/null
}

# after the table: each device back to ok within $1 minutes (a backup is checked every five)
release() {
	DEVS=$ALL
	step "released: every modem back to «ok» within $1 min"
	left=$ALL t0=$(date +%s)
	clear=$(uci -q get medvemodem.wlmode.clear_s 2>/dev/null); case "$clear" in ''|*[!0-9]*) clear=180 ;; esac
	while :; do
		sample
		next=""
		for d in $left; do [ "$(level_of "$d")" = ok ] || next="$next $d"; done
		left=${next# }
		wlon=$(jget "$(ubus call medvemodem wlmode 2>/dev/null)" '@.wlmode.on' | tr 'A-Z' 'a-z')
		[ -z "$left" ] && [ "$wlon" != true ] && break
		# the whitelist mode goes off clear_s after the carrier is whole: waited for too, so its settings are back
		lim=$(( $1 * 60 )); [ "$wlon" = true ] && lim=$(( lim + clear ))
		[ $(( $(date +%s) - t0 )) -ge "$lim" ] && break
		sleep "$EVERY"
	done
	for d in $ALL; do
		case " $left " in *" $d "*) warn "$d is still $(level_of "$d") after $1 min" ;; *) ok "$d is ok again" ;; esac
	done
	[ "$wlon" = true ] && bad "the whitelist mode is still on after the release (its manager's settings are not given back)"
	[ "$wlon" = false ] && ok "the whitelist mode is off"
	return 0
}

scenarios() {
	MIN=$1
	ALL=$(modem_devs | tr '\n' ' ' | sed 's/ $//')
	[ -n "$ALL" ] || { bad "no connected modem with a device"; return; }
	note "modems: $ALL; style $STYLE, $MIN min a phase"
	k=0
	for d in $ALL; do
		k=$((k + 1))
		phase "$k-$d" whitelist "$d=$STYLE" "$MIN"
	done
	[ "$(echo $ALL | wc -w)" -gt 1 ] && phase all whitelist "$(echo $ALL | sed "s/ /=$STYLE,/g")=$STYLE" "$MIN"
	phase release release "$MIN"
}

RWAIT="${MM_STAND_RADIO_WAIT:-180}"
RSTEP="${MM_STAND_RADIO_STEP:-5}"

dev_json() { ubus call medvemodem device "{\"id\":\"$1\"}" 2>/dev/null; }

online() {
	d=$(dev_json "$1")
	[ "$(jget "$d" '@.session.state')" = connected ] || return 1
	case "$(jget "$d" '@.uplink.reach.level')" in ok|limited) return 0 ;; esac
	return 1
}

# online within RWAIT s; the seconds it took on stdout
online_within() {
	t0=$(date +%s)
	sleep "$RSTEP"
	while :; do
		online "$1" && { echo $(($(date +%s) - t0)); return 0; }
		[ $(($(date +%s) - t0)) -ge "$RWAIT" ] && return 1
		sleep "$RSTEP"
	done
}

# a radio change over: its state once it is not waiting or rolling back (RWAIT s at most)
change_settled() {
	t0=$(date +%s)
	while :; do
		st=$(jget "$(dev_json "$1")" '@.radio_settings.change.state')
		case "$st" in waiting|rolling_back|applying|'') ;; *) echo "$st"; return 0 ;; esac
		[ $(($(date +%s) - t0)) -ge "$RWAIT" ] && { echo "${st:-none}"; return 1; }
		sleep "$RSTEP"
	done
}

json_list() { l=""; for x in "$@"; do [ -n "$x" ] && l="$l${l:+,}\"$x\""; done; echo "[$l]"; }
is_true() { case "$1" in true|True|1) return 0 ;; esac; return 1; }

radio_set() {
	r=$(ubus call medvemodem radio_set "{\"id\":\"$1\",\"bands\":$2,\"wait_s\":$RWAIT}" 2>&1)
	why=$(jget "$r" '@.refused')
	[ -z "$why" ] || { bad "$3: refused ($why)"; return 1; }
	why=$(jget "$r" '@.error')
	[ -z "$why" ] || { bad "$3: $why"; return 1; }
	st=$(change_settled "$1") || { bad "$3: the change is still $st after $RWAIT s"; return 1; }
	case "$st" in rolled_back|failed|rollback_failed) bad "$3: the change ended $st"; return 1 ;; esac
	s=$(online_within "$1") || { bad "$3: not online within $RWAIT s"; return 1; }
	ok "$3: online after ${s} s ($st)"
}

radio() {
	id=$1
	step "radio on $id: a band off and back, then a soft radio restart"
	online "$id" || { bad "$id is not online (connected, its check ok or limited): nothing started"; return; }
	d=$(dev_json "$id")
	is_true "$(jget "$d" '@.radio_settings.writable')" || { bad "$id: its radio settings are read only ($(jget "$d" '@.radio_settings.why_read_only'))"; return; }
	BANDS=$(jget "$d" '@.radio_settings.bands[*]')
	c=$(ubus call medvemodem cells "{\"id\":\"$id\"}" 2>/dev/null)
	SERVING="" i=0
	while [ -n "$(jget "$c" "@.cells[$i].type")" ]; do
		[ "$(jget "$c" "@.cells[$i].type")" = lte ] && is_true "$(jget "$c" "@.cells[$i].serving")" &&
			SERVING="$SERVING $(jget "$c" "@.cells[$i].band")"
		i=$((i + 1))
	done
	note "bands: $(echo $BANDS); serving LTE: ${SERVING:-unknown}"
	DROP=""
	if [ -n "$SERVING" ] && [ "$(printf '%s\n' $BANDS | grep -c '^eutran-')" -ge 2 ]; then
		for b in $BANDS; do
			case "$b" in eutran-*) ;; *) continue ;; esac
			printf '%s\n' $SERVING | grep -qx "${b#eutran-}" || { DROP=$b; break; }
		done
	fi
	if [ -z "$DROP" ]; then
		note "no LTE band to spare (one band, or the serving one unknown): the band step skipped"
	else
		REST=$(json_list $(printf '%s\n' $BANDS | grep -vx "$DROP"))
		radio_set "$id" "$REST" "$DROP off" || return
		radio_set "$id" "$(json_list $BANDS)" "the bands as they were" || return
		now=$(jget "$(dev_json "$id")" '@.radio_settings.bands[*]' | sort | tr '\n' ' ')
		[ "$now" = "$(printf '%s\n' $BANDS | sort | tr '\n' ' ')" ] && ok "the bands read back as they were" ||
			bad "the bands read back $now, not $(echo $BANDS)"
	fi
	r=$(ubus call medvemodem recover "{\"id\":\"$id\",\"level\":\"radio\",\"reason\":\"user_requested\",\"wait\":true}" 2>&1)
	why=$(jget "$r" '@.refused')
	[ -z "$why" ] || { bad "radio restart: refused ($why)"; return; }
	s=$(online_within "$id") && ok "radio restart: online after ${s} s" || bad "radio restart: not online within $RWAIT s"
}

mkdir -p "$OUT" || exit 1
: >"$OUT/report.txt"
configs >"$OUT/uci-before.txt"
MODE=${1:-}
case "$MODE" in
ro)
	ro
	;;
soak)
	case "${2:-}" in ''|*[!0-9]*) echo "usage: medvemodem-stand.sh soak <minutes>" >&2; exit 2 ;; esac
	START=$(date +%s)
	step "soak for $2 min, a sample every $EVERY s: leave a MedveModem page open in a browser"
	watch_for "$2"
	judge soak
	;;
whitelist)
	case "${3:-}" in ''|*[!0-9]*) echo "usage: medvemodem-stand.sh whitelist <netdev>[=style],... <minutes> --yes [--block] [--dns strict]" >&2; exit 2 ;; esac
	YES=0 BLOCK=0 prev=""
	for a in "$@"; do
		case "$a" in --yes) YES=1 ;; --block) BLOCK=1 ;; esac
		[ "$prev" = --dns ] && [ "$a" = strict ] && DNS_STRICT=1
		prev=$a
	done
	[ "$YES" = 1 ] || { echo "whitelist takes the internet of $2 away for $3 min: add --yes" >&2; exit 2; }
	START=$(date +%s)
	whitelist "$2" "$3"
	[ -s "$OUT/samples.tsv" ] && judge whitelist
	;;
scenarios)
	case "${2:-}" in ''|*[!0-9]*) echo "usage: medvemodem-stand.sh scenarios <minutes> --yes [--style drop|reset] [--dns strict]" >&2; exit 2 ;; esac
	YES=0 BLOCK=0 STYLE=reset prev=""
	for a in "$@"; do
		case "$a" in --yes) YES=1 ;; esac
		[ "$prev" = --dns ] && [ "$a" = strict ] && DNS_STRICT=1
		[ "$prev" = --style ] && STYLE=$a
		prev=$a
	done
	case "$STYLE" in drop|reset) ;; *) echo "--style drop or reset" >&2; exit 2 ;; esac
	[ "$YES" = 1 ] || { echo "scenarios take each modem's internet away in turn, $2 min a phase: add --yes" >&2; exit 2; }
	scenarios "$2"
	;;
radio)
	case "${2:-}" in ''|--*) echo "usage: medvemodem-stand.sh radio <device_id> --yes" >&2; exit 2 ;; esac
	case " $* " in *" --yes "*) ;; *) echo "radio changes the bands of $2 and restarts its radio: add --yes" >&2; exit 2 ;; esac
	radio "$2"
	;;
*)
	sed -n '2,39p' "$0" | sed 's/^# \{0,1\}//'
	exit 2
	;;
esac
unchanged
say ""
say "$FAILS failure(s), $WARNS warning(s); report in $OUT"
exit "$FAILS"

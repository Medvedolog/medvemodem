# MedveModem 0.16.0 Alpha 1 r35 — Release Highlights

## 0.16.0-alpha1-r35


- **The service's memory no longer grows all day:** a modem's day of traffic history took about 550 KB and grew for
  24 hours (8.1 → 9.9 MB overnight on a bench with 6 modems). Now about 20 KB a modem, nothing allocated every 5 s.
- **A modem's day and month traffic survives a reboot:** written to flash once a day and when the service stops (the
  SIM's quota has been on flash since October).
- **A modem stuck in its fastboot loader** (as after a power-up in some M.2 slots, e.g. a DW5821e in a Huasifei
  WH3000 Pro) is restarted by the service: never a firmware write, 3 tries at most; the modem's journal, the system
  log and the bot say so. `fastboot_exit '0'` turns it off.
- **TTL:** a modem in router mode (HiLink, ZTE, UFI, a phone) lowers the TTL itself, so the service sets 65 there and
  64 reaches the network. A TTL rule set outside MedveModem (a file in `/etc/nftables.d`, `firewall.user`, …) is found
  and pointed out on the modem page and by the bot.
- **A ZTE's page through the MedveModem link** no longer waits forever: its web ends headers with a bare line feed,
  which the proxy now reads.
- **FM350 on Tele2:** when the IPv4 activation hangs without an answer, IPv4v6 is tried (before, only after an error).
- **T99W368 and T99W373:** network mode, bands and the LTE cell lock with `AT+` commands (the T99W175's set with
  another prefix); the service finds which prefix the modem takes.
- **Upgrade:** the service restarts once, not twice, and procd gives it 15 s to stop (a second restart 5 s later
  killed the just-started service and was counted as a crash).
- **Supported modems list:** test dates with the year, firmware versions named "OpenWrt 25.12".

# MedveModem 0.16.0 Alpha 1 r60 — Release Highlights

Everything since the last public release, r50.

## Modems and recovery

- **A modem no longer hangs «up» for hours after a USB hub drop:** a network device gone, down or without an address
  for two passes in a row means the session fell, and it is brought up again. A modem under ModemManager back on USB
  comes up within seconds; one the service connects itself (an FM350) as soon as its network device is back.
- **A hung uqmi/umbim no longer holds the modem until a reboot:** a helper hung on the modem's port is stopped; a T77
  (DW5821e) gets no direct QMI connection while ModemManager is installed; a gone modem's interface no longer disturbs
  the modem now in its port.
- **A manual modem reboot works even when the profile does not declare it** («manual only»), and its result is checked
  for 3 minutes: radio on, one USB reconnect, then advice to replug. A hung control channel gets a USB reset after the
  modem's own restart.
- **A modem moved to another port is recognised there** by its IMEI or SIM (also without a USB serial: a T77 with a
  placeholder serial, HiLink, router sticks); the old card goes by itself. Identical sticks and a SIM moved between them
  are not mixed up.
- **A fast read for aiming antennas:** «Fast read» on «Network and signal» refreshes the antennas, the carrier
  aggregation and RSRP/SINR every 3 s instead of 30 for 10 minutes, so the right direction and a chain that fell off
  show. A speed test turns it on by itself; only that modem is read faster.
- **A 4G stick running OpenWrt (MSM8916: HMUF02, UFI003 and the like) connects** as a router over USB, and so do Android
  phones tethering over NCM.
- **A USB composition switch waits for a program working on the modem's port** and says what it waits for.
- **Radio:** taking 5G (or 3G, 4G) off works again (an FM350 stayed in 5G), and the FM350 no longer rolls back a change
  whenever 3G bands are in the list. 5G NSA and SA band masks are kept apart (Foxconn, Quectel): a band change no longer copies one mode's bands
  into the other. Foxconn band lists read whole; bands are not changed after an incomplete read; a rollback never reaches
  another modem. EP06 receive chains, FM350 temperature.
- **FM350 5G mode:** «SA and NSA», «SA only» or «NSA only» on the modem page, applied through flight mode (about 10 s
  offline), read back, and rolled back when the modem refuses it or finds no network. «All bands» is written as the
  modem's factory set, so it builds its carrier aggregation again; the chosen modes and bands are written again before
  each dial after the modem forgot them; 5G taken off no longer brings a reconnect at every attachment. Single
  temperature spikes no longer reach the chart or the warnings.
- **Cell lock on Quectel RM520N/RM500Q, EM12-G and EM160R** (LTE, `AT+QNWLOCK`) when the service drives the modem: read,
  written on its own and rolled back from its snapshot. The T99W373 no longer offers a 5G cell lock it would get in the
  wrong form.
- **An address changed quietly by the network no longer leaves a dead connection:** once a minute the service compares
  the modem's address with the interface's on modems it dials itself (FM350 and others) and brings the connection up
  again at once when they differ.
- **New profiles:** Quectel EM12-G, EM160R-GL, RM520N-GL (USB), ZTE MF286, MF286D, MF286R; a ZTE MF79U in CD-ROM mode
  waits for usb-modeswitch.

## Phone app access

- **A phone app connects with a QR code:** «Settings → Notifications → Phone app» makes a separate login for the app.
  The app sees the modems, can connect them, send SMS, run a speed test and the fast read, but gets no shell, no files
  and no other router settings; AT commands only when allowed. «Remove the login» ends a connected app at once. Nothing
  is typed on the router by hand. App authors: `docs/APP-INTEGRATION.md`.

## eSIM

- **A stopped eSIM operation leaves no channel taken on the card:** a stuck lpac is asked to end first, so the AT bridge
  closes its channel.

- **The eSIM of a paused modem is read,** and in the SIM slot the modem has active, not always the first (also right
  after a slot switch).
- **One eSIM card** on the SIM tab: «Check for an eSIM», then «Read the eSIM»; when ModemManager has to let go of the
  modem, the same press asks.
- **While ModemManager has let go of the modem, its card says «eSIM work in progress»,** not «no connection». After a
  profile switch the modem goes back at once and registers again, so the operator follows the new profile; a modem
  under ModemManager comes up by itself after an eSIM read.

## Failover and settings

- **Failover leaves routes it did not make alone:** an administrator's route with metric 40100 is kept, a route that looks
  like an old version's penalty is only shown, with «Restore priority». Pinning's penalty is given once; failover's
  memory survives a restart.
- **«Make main» no longer freezes the service** while routes change.
- **A freeze or a pause is no longer lost silently on a full flash:** the page says «only until the service restarts»,
  and the service keeps trying.
- **The service no longer saves another program's unsaved settings to the flash** (network, dhcp, firewall, QModem):
  podkop-exp 0.8.25+ keeps its dnsmasq redirect in memory, and on a full flash a save could leave the dhcp file empty.
- **«Remove from the list»** removes a disconnected modem's card everywhere and never erases its settings.
- A modem card with a SIM quota shows today's traffic beside what is left.

## Whitelist mode

- Settings changed while the mode is on apply by themselves; the mode can be saved without servers chosen.
- A rule switched off in podkop-exp is refused instead of reported as on (0.8.26 routes nothing through it).
- podkop-exp 0.8.25's «Direct + fallbacks» rules and rules named «…-direct» no longer show a false leak; unsaved edits of the proxy manager are not
  saved along with ours; the active link under whitelists is highlighted.

## Telegram bot

- **«🔌 USB devices»:** buses, VID:PID, speed, the modem on each port, and a USB controller restart with confirmation.
- Reports instant USB drops and a modem whose recovery has tried every step.
- **Memory no longer grows over time**; after many vanished modems a new modem's log is read again.

## Other

- **A USB reset does not touch a mounted disk** (eMMC/NVMe, LVM/LUKS on a USB disk, the system root, swap); an
  unreadable mount list is a refusal.
- **TTL:** a client's own TTL no longer slips through with merged UDP bursts; the offload warning shows only when the
  modem is really offloaded.
- **SMS are not lost:** nothing is deleted from the modem until the archive is on the flash.
- The installer fetches SHA256SUMS through the proxy when only GitHub's download server is blocked.
- Fixes from the external code audits of r51–r58; end-to-end tests of the live engine with the real LuCI pages and the bot.

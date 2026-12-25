# MedveModem 0.16.0 Alpha 1 r50 — Release Highlights

Everything since the last public release, r38.

## Modems and recovery

- **A hung modem is restarted by itself:** when the modem stops answering ModemManager over QMI/MBIM (or QMI runs out of
  clients), MedveModem restarts it with `AT+CFUN=1,1` as long as its AT port answers, then tries a USB reset, and only
  then asks you to unplug the power. The FM350 and Huawei sticks are left out: the command harms them.
- **ModemManager not taking a modem:** restarted once when it sees no modem at all, never during a recovery; a fragile
  modem (DW5821e/T77W968) is not read over AT while ModemManager probes it; the recovery no longer loops for hours.
- **A gone modem's interface no longer comes up on the modem now in its port** (wrong APN, lost route); a stuck
  `NO_DEVICE` after «no SIM» is cleared; an interface of another modem manager (`xmm`) is left alone.
- **A changed USB composition no longer leaves the modem offline:** an interface still set up for MBIM on a modem now in
  QMI (or back) is rewritten by itself, keeping its APN.
- **A modem's profile by hand** (modem page → Settings); T99W175 told by its firmware; a ZTE no longer inherits another
  modem's name; ZTE/Longcheer storage mode explained.
- **Modem settings, «Who drives the modem»:** which service drives it now and which its profile advises.
- **Carrier aggregation:** every active carrier framed; RSRP/RSRQ of the secondary bands where the modem reports them.
- **QModem core 3.3.0_p20261117**; the FM350 no longer shows the operator «Generic».

## Internet checks and failover

- **A link without the internet is no longer taken for one:** after the plain check passes, MedveModem checks again
  through the modem as phones do (HTTPS with the certificate verified, `generate_204`). A carrier proxy, a zero-balance
  page or silence twice in a row takes the link down; only proof of the internet brings it back.
- **A backup is «ready» only after a recent check**, and the time of that check is shown.
- **Pinning:** a pin left on a gone modem is shown and can be cleared; a pin taken off while no link answers sends the
  traffic back.
- **A frozen modem is touched by no one:** no SMS/USSD, checks, settings, pinning, reordering or TTL probes.

## Updates

- **The owfeed repository** as a second update source (in case GitHub is blocked): updates come from whichever has the
  newer version; pre-releases are ordered correctly (alpha < beta < rc < release).
- **OpenWrt SNAPSHOT** gets the 25.12 packages; update from LuCI and lpac work on MIPS (BusyBox awk).
- Installing the LuCI package no longer cuts off the page that installs it.

## Telegram bot

- **«Channels»:** each channel with state, operator, latency and signal; ⬆️/⬇️ right in the list; a channel's screen with
  make main, pin, «Manual only», speed and services; `/whitelists`.
- **«Maintenance»:** restart MedveModem (with ModemManager and QModem), reboot the router (guarded).

## Whitelist mode

- **The «direct» section:** the LAN is routed through the tunnel whole only with the never-through-the-tunnel sites
  section in place; a button puts it above the tunnel; a site check takes the LAN out of the tunnel if a listed site
  leaks into it.
- podkop-exp 0.8's configuration and mixed proxy login honoured; manual on/off kept across restarts.

## Other

- **SMS alerts:** recipients added and deleted right on the Notifications page.
- **Incoming TTL** watched (a carrier sending TTL 1 is shown) and optionally raised for the LAN, after port forwarding.
- **The wired WAN's traffic counted in full** with hardware flow offload.
- **CLI tables** on a terminal (`list`, `status`, `uplink`, `show`), JSON with `--json`; serials, EID and PIN masked.
- **A proxy password with a space or `*`** kept whole; the router's own services are never restarted by
  «restart services when the internet is back».
- Fixes from three external code audits.

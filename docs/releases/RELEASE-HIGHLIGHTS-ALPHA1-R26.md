# MedveModem 0.16.0 Alpha 1 r26 — Release Highlights

## 0.16.0-alpha1-r26 (with r15–r25)

- **Whitelist emulation on the «Whitelists» page**: a readiness check before an operator's whitelist comes. For 5–30
  minutes only what whitelists keep (their sites and the community's list) goes through the chosen channel, the rest is
  cut as an operator does; the card shows whether MedveModem sees the whitelist, whether the whitelist mode switched on
  and whether the internet works through the tunnel. It ends by itself, with «Stop now» or a reboot; no network or
  firewall reload, its start and end in the system log.
- **One service check**: LuCI's «Channel check» moved into «Whitelists → Service check» beside «Check DNS», through one
  channel or all of them (modems, a wired WAN, Wi-Fi); the bot has one «Check the services» with «All channels». Of the
  four operators' sites only the one of the modem's SIM operator is asked.
- **DNS under whitelists**: the DNS check asks the resolvers that answer under the Belgorod region's whitelists and
  Yandex's, and says which answered through the modem; LuCI's tips name them.
- **The SIM slot of a T77W968 (DW5821e-eSIM) or T99W373** can be switched from the AT console (`AT^SWITCH_SLOT=1`, back
  with `=0`), asked first: ModemManager and QMI see only one slot on these modems.
- **Modems moved between ports keep their interfaces apart**: a router-mode modem (E3372, UFI) that leaves takes its
  interface down and brings it up on its return; a modem behind a hub in an absent modem's port no longer «repairs» that
  modem's interface; a ZTE put back waits for its IMEI from its web.
- **The dashboard card by meaning**: signal numbers coloured by the bars' scale, the speeds after the internet's words,
  the temperature after the state, the APN in the SIM line; the head counts only the modems on USB.
- **The modem page**: «Measure the speed» from «More options» measures in place; FCC unlock, the USB composition and the
  eSIM check moved to «Settings»; menu items no longer break words.

- **Each modem keeps its own name, settings and interface when modems share or swap ports.** A modem without a serial
  number is known by its USB port; another modem plugged into that port used to take its name, connection settings and
  `mmN`. They now remember the modem's maker (USB VID) and, once it is read, its IMEI: another modem in that port is a
  new device, and everything of the previous one waits until it is back. A modem with two USB compositions (e.g.
  T99W175 in QMI and MBIM) keeps its interface across them; two modems of one maker swapped between ports each get
  their own back; a router-mode modem (HiLink, UFI) keeps its interface after its IMEI is read from its web page.
- **"Forget the modem saved for this port"** in the modem page's "More options": for when one modem took another's
  place and the two cannot be told apart. The name, settings, interface and pause of this port's modem and of those
  that stood in it before are deleted, and the modem in the port starts afresh.
- **A paused modem is left alone everywhere**: USB configuration, bands and network mode, eSIM, PIN entry, the USB mode
  switch and the subnet move on a clash no longer touch it, and a swap between ports never drops its pause. "Restart
  the USB controller" and port power name the paused modems they would switch off.
- **"Fix" on a modem card fixes in place**: it runs the next recovery step the service takes for this trouble, with a
  confirmation when the link breaks, and the card names the step while it runs. With no step to take (SIM, the
  modem's configuration, the operator's refusal, all steps done) it opens the modem page as before.
- **The modem page's "More options"** has the dashboard card's actions: set as primary, pin as the only channel,
  disconnect or switch on, pause management, measure the speed. **Its cards can be reordered** with ↑ and ↓
  ("Change the order" under each tab), kept in this browser.
- **SMS**: a SIM's old messages are no longer forwarded when a modem connects, and one SMS reaches Telegram and the
  forwarding once, however it is read (only a salted fingerprint is kept, never the number or the text).
- **The subnet clash advice names a free subnet** instead of a fixed example address.
- **Dashboard**: cards of modems not under ModemManager (FM350, E3372-325…) no longer grey out as "stale" every other
  minute, and the active card keeps its height while the speeds change. The wired WAN is always a row of the channels
  table, and Status → Overview lists wired channels beside the modems.
- **Quectel EP06**: "Restart network search" and "Reboot modem" go through ModemManager, as on the T99W175.
- **Telegram bot**: the status names the proxy Telegram goes through, with its kind and address (never the login),
  and says what the internet was while a check is under way.
- **Stability**: the service no longer crashes when a modem moves to a port that already has its section, nor on a
  broken SMS list from QModem or an impossible SMS date from a modem's web; cleaning up QModem's old interfaces takes
  them down one by one instead of reloading the network; settings no longer bounce back and forth between modems.

**Validation:** five external code reviews (r15–r20) and the bench of r20–r25, each finding confirmed by a test; the full host suite (service,
bot on both ucode pins, LuCI in Chromium), package installs on OpenWrt 24.10 and 25.12 and the six-target SDK build pass
before the release.

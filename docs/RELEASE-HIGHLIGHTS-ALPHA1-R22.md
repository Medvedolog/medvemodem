# MedveModem 0.16.0 Alpha 1 r22 — Release Highlights

## 0.16.0-alpha1-r22 (with r15–r21)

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

**Validation:** five external code reviews (r15–r20), each finding confirmed by a test; the full host suite (service,
bot on both ucode pins, LuCI in Chromium), package installs on OpenWrt 24.10 and 25.12 and the six-target SDK build pass
before the release.

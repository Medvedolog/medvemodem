# MedveModem 0.16.0 Alpha 1 r31 — Release Highlights

## 0.16.0-alpha1-r31

- **USSD through the modem's own AT port first, one request only**: a request goes through MedveModem's free AT port and
  answers within seconds; through ModemManager only when MedveModem has no port of its own (ModemManager's port is never
  taken). No second try on the other path: an extra request on LTE takes the modem off the network for a while. When the
  AT port fails, the modem's next request goes through ModemManager, and the other way round.
- **USSD from the Telegram bot no longer gives up early**: it waited 90 s and said «no answer» while the service still
  waited; it now waits 100 s, then says the answer will come later and adds it to the same message. A failure is named
  («The modem refused the request (+CME ERROR: N)», «USSD is not supported by the operator or the modem»).
- **The dashboard's table shows what the cards show**: the SMS and web icons by the name, a hot modem's temperature, a
  recovery's step, the speed now and the last speed test (a test run from a row's menu was shown nowhere), «Remove from the
  list» for an unplugged modem; an opened row shows the radio, the SIM and APN, the data cap and the notes.

## 0.16.0-alpha1-r30 (with r27–r29)

- **SIM slot choice for modems MedveModem drives itself**: the second SIM or eSIM slot of a modem not under ModemManager
  can now be picked in «Settings» → «SIM card» → «SIM slot», by the modem's own command (Foxconn T77W968, T99W175, T99W373,
  T99W640, Thales MV32-W, Fibocom FM350, Quectel). Only on a confirmed button; the service checks that the modem really
  moved to the new slot and reconnects only that modem. A firmware's refusal is shown as a refusal, never as success, and
  the service never switches back by itself. Modems under ModemManager keep ModemManager's own switch.
- **Traffic leaves a whitelisted channel**: when the main channel is under an operator's whitelist and another channel
  gives the whole internet, the traffic moves there and the whitelist mode switches on; it comes back once the whitelist
  is lifted. A whitelist on a backup channel is told by SMS and the bot, marked «(backup)», with how long it lasted.
- **A modem without a SIM is no longer reset round and round**: the service reads «no SIM» from the modem (an empty eSIM
  slot included) and leaves it instead of going down the recovery steps to a USB reset.
- **Modems come back by themselves**: a dial refused while the modem was busy is retried; the interface of a modem not
  under ModemManager is brought up again like the others; a silent AT port is mended (its interface rebound, then the
  modem's USB reset through the recovery), and only while the port is still this modem's.
- **A Huawei HiLink moves off a taken subnet by itself** on a clash with the LAN or another modem.
- **A build for MT7621** (`mipsel_24kc`: Xiaomi R3G and its kin) on OpenWrt 24.10 and 25.12, without QModem.
- **Whitelist emulation** says what the service sees after its end («still yes» while it checks again, then «no: full
  access restored») and what to expect on a backup channel.
- **An update under a whitelist**: the downloaded packages are installed without the network first, instead of hanging
  on the package lists.
- **Telegram bot**: the modem list shows the modems on USB and those unplugged in the last half hour, a bouncing one
  marked «unstable USB»; a proxy's address is shown («SOCKS5: 192.168.10.1:18080»); Telegram is reached through the
  operator's own proxy by Telegram's real address when the proxy fails by name.
- **A change of the modem's managing service** (ModemManager to MedveModem) says «The previous service is releasing the
  modem…» for its first minute instead of a conflict error.
- **Safer**: the ZTE web login never sends the password on a broken answer; SMS alerts name a channel right whatever its
  name.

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

**Validation:** five external code reviews (r15–r20) and the bench of r20–r30, each finding confirmed by a test; the full host suite (service,
bot on both ucode pins, LuCI in Chromium), package installs on OpenWrt 24.10 and 25.12 and the SDK build of every target pass
before the release.

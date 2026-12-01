# MedveModem 0.16.0 Alpha 1 r33 — Release Highlights

## 0.16.0-alpha1-r33

- **A "SIM" tab on the modem page:** SIM state, slots, PIN/PUK, label, SMSC, data cap, eSIM, the eSIM check and forbidden
  networks in one place (previously spread across Settings and Diagnostics).
- **What became of the modem after an eSIM profile or SIM slot change:** a toast at once ("checking the network
  registration, up to 3 minutes…"), then the outcome: online with the operator and generation, 2G only without internet,
  registered without internet, refused by the network, no SIM. When the modem is not online, "Switch back" is offered
  (the service never switches back by itself). The Telegram bot sends the same outcome. The SIM is read again afterwards,
  so "MegaFon on the Beeline network" no longer sticks after a profile change.
- **2G in words:** a registration in 2G only is explained on "Network and signal".
- **A modem that finds no network can be reached again:** an interface taken down by hand is no longer raised by the
  service, and a dial still running is stopped; after "no network registration" the next dial waits 30 s, 1, 2, then 5 min,
  leaving the AT port free in between (the console, eSIM and slot switch used to get "busy").
- **"Reconnect the modem over USB" with a hung port:** the modem's AT jobs are stopped instead of blocking the reconnect.
- **Dell DW5821e / T77W968, as other projects treat it:** this family's AT is fragile, so the service reads signal, cells
  and settings only once the connection is up, one command at a time; choosing direct control (QMI/MBIM) shows that
  ModemManager is more reliable for this model. The T77's signal in native mode is back (its GCF firmware ignores the
  identity queries, and the reading stopped before the levels).
- **Handing a modem back to ModemManager:** ports withdrawn from ModemManager are reported back at once, not after a minute
  or more.
- **"Ports and devices":** a modem offers "Reconnect the modem over USB" and "Restart the USB controller", a controller its
  restart, each confirmed with what goes down.
- **Small things:** no lone dash after the operator badge; "Direct management unavailable" no longer appears while a
  modem reconnects; the service's English phrases on the modem page are in Russian; "Interfaces without a modem" with a
  normal-width button; proofread r33 texts.
- **Publishing:** the public build expects eight archives (with mipsel_24kc), not six, otherwise no release was made.
- **After the external audit of r33:** a paused modem is no longer raised a minute after "Pause management"; the service no
  longer leaks memory on every SIM slot read (since r30); the check after a SIM change no longer says "online" from the old
  profile's connection or reads levels of before the change; the DW5821e's fragile AT waits only while connecting, so a modem
  without a SIM or with a wrong APN is read again; the pause between dials starts over after a SIM change; a USB reset no
  longer runs a port rebind beside it; the page offers one "Switch back" for the latest change, stops its checks when left
  and does not lock the slot button after a failed request; the bot sends the outcome at once.
- **USSD on LTE:** any modem on LTE asks before a USSD, in LuCI and in the bot: it may fall back to 3G for it, where the
  network may refuse the SIM. A modem that lost its registration after a USSD is re-registered at once (it used to wait for
  the modem to find the network, and the T99 stayed searching until reconnected by hand); its next USSD on LTE is sent only
  after a second confirmation.

## 0.16.0-alpha1-r32

- **No more service crashes with a modem page open:** bench builds r30–r31 crashed roughly once a minute while the page of an FM350 or T77 managed by MedveModem was open. Fixed, and backed by tests covering every modem page call across all real profiles, plus AddressSanitizer on every build.
- **Native signal metrics:** T77, T99, Quectel, SIMCom, Telit, and Sierra modems managed natively by MedveModem now report RSRP, RSRQ, and SINR from their serving-cell commands when standard commands return none.
- **No duplicate operator names:** fixed redundant labels like "MegaFon in the MegaFon MegaFon network" when a SIM is on its home network.
- **No stale USB power warning after a bus reset:** a modem that came back after a USB bus reset no longer shows "USB power failure" for 10 minutes, and recovery is no longer held meanwhile.

## 0.16.0-alpha1-r31

- **USSD via MedveModem's AT port first, single attempt only:** requests use MedveModem's free AT port for faster replies and fall back to ModemManager only when no free AT port exists (ModemManager's port is never taken). No automatic retry on the alternate path, avoiding extra LTE requests that temporarily drop the modem from the network. If the AT port fails, the next request uses ModemManager, and vice versa.
- **Telegram bot USSD no longer times out prematurely:** instead of giving up after 90 s while the service is still waiting, the bot now waits 100 s, notifies that the reply may arrive later, and updates the same message when it does. Failures now show the exact reason (e.g., "The modem rejected the request (+CME ERROR: N)", "USSD is not supported by the operator or the modem").
- **Dashboard table parity with cards:** table rows now show SMS and web icons next to the name, high-temperature warnings, active recovery steps, live throughput, the last speed test (tests triggered from a row menu were previously hidden), and "Remove from the list" for unplugged modems. Expanding a row shows radio info, SIM/APN, data cap, and notes.

## 0.16.0-alpha1-r30 (with r27–r29)

- **SIM slot switching for natively managed modems:** modems managed directly by MedveModem can now switch to their second SIM or eSIM slot via Settings → SIM card → SIM slot using vendor commands (Foxconn T77W968, T99W175, T99W373, T99W640, Thales MV32-W, Fibocom FM350, Quectel). Switching requires confirmation; the service verifies the active slot afterward and reconnects only that modem. Firmware rejections are reported honestly, and the service never reverts slots automatically. Modems under ModemManager continue using ModemManager's switch.
- **Failover out of whitelisted channels:** when the primary channel hits an operator whitelist and another channel has full internet access, traffic moves to it (otherwise, whitelist mode activates); traffic returns once restrictions are lifted. Whitelists on backup channels are reported via SMS and the Telegram bot with a "(backup)" tag and duration.
- **No more reset loops without a SIM:** the service detects "no SIM" (including an empty eSIM slot) and stops escalating recovery steps instead of looping down to a USB reset.
- **Automatic modem recovery:** dial attempts rejected while a modem is busy are retried; interfaces for natively managed modems are brought back up automatically like others; unresponsive AT ports are recovered via interface rebind and, if needed, USB reset — only while the port still belongs to the same modem.
- **Automatic subnet conflict resolution for Huawei HiLink:** automatically moves to a free subnet if its address clashes with LAN or another modem.
- **MT7621 target (`mipsel_24kc`):** added builds for Xiaomi R3G and similar routers on OpenWrt 24.10 and 25.12 (without QModem).
- **Whitelist emulation status:** clearly reports post-emulation recheck status ("still yes" while rechecking, then "no: full access restored") and explains backup-channel behavior.
- **Updates under whitelists:** downloaded packages are installed offline first instead of stalling on remote package lists.
- **Telegram bot:** the modem list displays connected USB modems and those unplugged within the last 30 minutes, marking flapping devices as "unstable USB"; proxy addresses are shown ("SOCKS5: 192.168.10.1:18080"); custom proxies fall back to Telegram's direct IP if hostname resolution fails.
- **Cleaner service handovers:** switching a modem from ModemManager to MedveModem displays "The previous service is releasing the modem…" for the first minute instead of a port conflict error.
- **Security and formatting:** ZTE web login no longer sends credentials on malformed responses; SMS alerts format any channel name cleanly.

## 0.16.0-alpha1-r26 (with r15–r25)

- **Whitelist emulation on the "Whitelists" page:** test readiness before real operator restrictions hit. For 5–30 minutes, only whitelisted destinations (allowed sites and the community list) pass through the chosen channel while all other traffic is blocked just like an operator whitelist. The card shows whether MedveModem detects the whitelist, activates whitelist mode, and passes traffic through the tunnel. Stops automatically on timeout, via "Stop now", or after a reboot — with no network or firewall reload, and start/stop events logged to syslog.
- **Unified service check:** LuCI's "Channel check" moved to Whitelists → Service check alongside "Check DNS", supporting single-channel or all-channel checks (modems, wired WAN, Wi-Fi). The bot now has a single "Check the services" flow with an "All channels" option. Only the site matching the SIM's operator is queried instead of all four.
- **DNS under whitelists:** DNS checks now test resolvers reachable under Belgorod-region whitelists and Yandex DNS, reporting which ones responded through the modem; LuCI tooltips list them.
- **AT console SIM slot switch for T77W968 (DW5821e-eSIM) and T99W373:** available via `AT^SWITCH_SLOT=1` (and `=0` to revert) with confirmation, since ModemManager and QMI expose only one slot on these modules.
- **Stable interfaces across port changes:** router-mode modems (E3372, UFI) take their interfaces down on disconnect and bring them up on return; a modem behind a hub occupying an absent modem's port no longer "repairs" the absent modem's interface; reattached ZTE modems wait for IMEI lookup from their web UI.
- **Reorganized dashboard cards:** signal values colored using the signal-bar scale, speeds placed after internet status, temperature after connection state, APN in the SIM line; the header counts only attached USB modems.
- **Modem page polish:** "Measure the speed" under "More options" runs in place; FCC unlock, USB composition, and eSIM check moved to "Settings"; menu items no longer break words mid-line.
- **Per-modem identity across port swaps:** modems without a USB serial number are tracked by USB port, vendor ID (VID), and IMEI once read. Plugging a different modem into the same port creates a separate entry while preserving the previous modem's name, settings, and `mmN` interface. Multi-composition modems (e.g., T99W175 in QMI and MBIM) retain one interface; swapped modems from the same vendor reclaim their own profiles; router-mode modems (HiLink, UFI) retain their interface after reading IMEI from the web UI.
- **"Forget the modem saved for this port"** under "More options": clears stored name, settings, interface, and pause state for a port when two indistinguishable modems overlap.
- **Paused modems stay untouched everywhere:** USB composition, bands/mode, eSIM, PIN entry, modeswitch, and subnet reassignment skip paused modems, and port swaps preserve the pause state. "Restart the USB controller" and port power-cycle warnings list any paused modems that will be powered off.
- **In-place "Fix" action on dashboard cards:** runs the next applicable recovery step with confirmation if it disrupts connectivity, showing the active step while running. When manual intervention is required (SIM, configuration, operator refusal, or exhausted steps), it opens the modem page as before.
- **Card actions and reordering on the modem page:** "More options" now includes primary selection, channel pinning, connect/disconnect, pause management, and speed test. Cards can be reordered with ↑ and ↓ ("Change the order" under each tab), saved per browser.
- **SMS deduplication:** old messages on a SIM are no longer re-forwarded on reconnect; each SMS is delivered to Telegram and forwarding targets once regardless of read path (tracked via salted fingerprints, never storing numbers or text).
- **Dynamic subnet conflict advice:** suggests an actually unused subnet instead of a hardcoded example.
- **Dashboard fixes:** cards for natively managed modems (FM350, E3372-325, etc.) no longer grey out as "stale" every other minute; active cards keep a fixed height as throughput updates; wired WAN always appears in the channels table and in Status → Overview.
- **Quectel EP06:** "Restart network search" and "Reboot modem" now run through ModemManager, matching T99W175 behavior.
- **Telegram bot:** status displays the active proxy type and address (never credentials) and retains the previous internet state while a check is in progress.
- **Stability:** fixed crashes when moving a modem to an already-configured port, parsing malformed QModem SMS lists, or handling invalid SMS timestamps from a modem web UI; stale QModem interfaces are torn down individually without reloading the network; settings no longer bounce between modems.

**Validation:** five external code reviews (r15–r20) and bench testing of r20–r32, with regression tests for each finding; full host test suite (service, bot on both ucode pins, LuCI in Chromium), package installation checks on OpenWrt 24.10 and 25.12, and SDK builds for all targets pass before release.

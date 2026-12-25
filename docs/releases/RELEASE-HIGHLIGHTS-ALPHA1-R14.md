# MedveModem 0.16.0 Alpha 1 r14 — Release Highlights

## 0.16.0-alpha1-r14 (with r13)

- **Interfaces of modems that are gone:** Settings → Modems → "Interfaces without a modem" lists the `mmN` interfaces
  left by modems no longer on the router, each with "Delete". One whose modem has been away 10 days is removed by itself
  unless it holds settings of yours other than the metric (`core.orphan_days`, `0` = never). A removed name is free
  again, so replugging no longer climbs to `mm10`.
- **"Pin as the only channel"** in a modem card's menu: all traffic goes through that modem, even when it has no
  internet and automatic switching is on; the other channels wait until it is unpinned. Without its own connection the
  others carry the traffic until it is back.
- **Why the traffic left a channel:** the cause is taken at the moment of the switch (modem not on USB, under recovery,
  connection dropped with netifd's code, no SIM or PIN needed, registration refused, no cable link, operator whitelist
  only, check addresses silent) and shown on the dashboard, in the channels table, on the card, in the modem's journal
  (with how long it lasted on the way back), in the switch alert and in the Telegram bot.
- **Whitelist mode with podkop-exp 0.8.11 and newer** (checked on 0.8.20): the rule's group is found by its label, as
  podkop now names it. A rule with fallback rows and no server chosen for the mode is left to podkop's own choice; the
  mode only routes the LAN and the router through it. Servers chosen for the mode are pinned as before.
- **A T99 left with a bare interface repairs itself** (r13): an interface that lost `proto` and `device` is written again
  from the retry path, not only from recovery.
- **QModem installs again from public releases** (r13), and the update check asks the right repository, saying GitHub's
  own error instead of "no build for your architecture".
- **LuCI under any theme:** frames, buttons, borders and tabs take the theme's colours (with fallbacks); width queries
  follow the content column, not the window, the Status → Overview table included.
- **Smaller fixes:** SMS "Refresh" no longer says "none new" when a message came; "Your scripts" in Settings is no longer
  squeezed; the operator shows for every modem on the Whitelists page; the Russian texts of r14 proofread.

**Validation:** the full host suite (service, bot on both ucode pins, LuCI in Chromium), package installs on OpenWrt
24.10 and 25.12 and the six-target SDK build pass before the release.

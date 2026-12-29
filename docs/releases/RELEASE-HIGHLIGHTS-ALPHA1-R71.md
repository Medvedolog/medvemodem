# MedveModem 0.16.0 Alpha 1 r71 — Release Highlights

Everything since r70. The bear taught the router to get its modems back more patiently, to say when it could not, and to
keep your home network out of dead tunnels.

## Connection

- If a modem did not come back after every step, the router resets it again after an hour, at most six times a day.
- When the automatic steps run out, you get one message: which modem, why, what was tried and what you can do.
- After a reset you can see how far the modem got: USB, SIM, network, address, internet.
- One modem pulled out or hung no longer gets in the way of another.
- Move a modem to another USB port and it keeps its network interface and its place in the order of channels.

## Whitelists

- Your network goes into the tunnel only when a server answers. If all servers die, it comes back out by itself.
- A whitelist is no longer taken for "no internet", so the modem is not reconnected for nothing.

## SMS and USSD

- A message the modem did not confirm is marked "not confirmed" and is not sent twice.
- ZTE web modems: an SMS counts as sent only when the modem says so. Olax F90 cannot send at all, and the page says that.

## Modems

- "5G" on modems in MBIM mode is shown only when 5G is really in use.
- FM350: the fast signal read now works, and the operator's packet size (MTU) is used.
- HP lt4220 shows its temperature.

## Pages and report

- `/report` starts with a summary in plain words: internet, modems, memory, temperature, missing packages. You can copy it
  from the page.
- "Compact view" for a wide screen, in the "Basic / Detailed" menu. It is off until you turn it on.
- A phone that shares its internet is shown like a modem if it runs an app with `phone_report` support.

## Updating

- Update from the router's page or over SSH, then reload the page with Ctrl+F5.

## We need your help

We have not yet tried these on real hardware: USSD and incoming SMS on the Quectel EC200A, and the fast read on the FM350. If
you have one of them, tell us how it went. If something broke, attach a `/report` and look through it before sharing.

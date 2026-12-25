# MedveModem 0.16.0 Alpha 1 r70 — Release Highlights

Everything since r60. The bear did not sleep: it fixed connections, learned to explain what went wrong, and makes less
noise.

## Connection

- If one modem freezes, the others keep working.
- An FM350 set to "4G only" gets online again.
- You can turn 5G off and back on. "5G" on the screen now means it is really in use.
- After a short break, a modem is back in service at once instead of waiting another 40 seconds.
- If a modem disappears and comes back, your channel order and settings stay as they were.

## What happened while you slept

- The new connection history shows when the internet went down, for how long, which modem took over and why.
- The router warns you when it or a modem overheats, memory runs low or the processor is overloaded. The message comes by
  Telegram or SMS.

## Telegram bot

- A shorter menu: seven buttons instead of ten, with the status right on the main page.
- The bot explains why a modem is offline and shows traffic, temperature and unread SMS.
- From the bot you can test the connection, see who is on your home network, and switch the SIM or an eSIM profile that is
  already loaded.
- `/report` sends you a file for troubleshooting. Phone numbers, IMEIs and passwords are hidden, but look through it before
  sharing.
- When your operator turns on whitelists, the bot tells you which modems are affected and which server now carries your
  internet.

## Router pages

- Network mode and bands are in one place, chosen with buttons.
- A mailbox full of long SMS still opens.

## Under the hood

- The main program file had grown to 20 thousand lines. We split it into separate parts and it is down to 6.4 thousand:
  bugs are easier to find, and new things can be added without breaking old ones.
- Nothing should change for you. If something works differently, that is a bug: please tell us.
- The code went through several outside reviews, and the serious bugs they found are fixed.

## Updating from r60

- Update from the router's page or over SSH, **not from the bot**: the old installer may stop halfway.
- If the service and the pages show different versions, run the update again.
- Then reload the page with Ctrl+F5.

## We need your help

We have not yet tested the update from r60 on OpenWrt 24.10, and we would like more people to try the FM350. If that is
you, tell us how it went. If something broke, attach a `/report`.

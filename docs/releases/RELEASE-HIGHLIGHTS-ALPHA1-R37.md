# MedveModem 0.16.0 Alpha 1 r37 — Release Highlights

## 0.16.0-alpha1-r37

- **Foxconn FCC unlock without ModemManager:** a modem in native mode whose radio is off is unlocked by the service
  itself when its «FCC unlock» is turned on (T77W968, T99W175, T99W373), in ModemManager's order: the new unlock, then
  the old one, then the radio on. The modem's journal says how it went.
- **T99W373:** its network mode and bands are read (checked on a tester's live modem); its 5G bands are written in two
  commands, NSA and SA, as the modem lists them.
- **Band guard:** once it gave the old bands back after the network was lost, the restriction no longer returns at the
  modem's next connection.
- **A second change of a kept network mode** (4G to 3G, say) is kept now; before, the service said «saved» and kept the
  old one.
- **USSD on LTE:** a forced USSD that keeps the registration clears the SIM's refusal.
- **Fastboot exit:** the command goes only to a known modem maker's loader, the very one seen, and never during a
  recovery, a connection or an eSIM operation.
- **Day and month traffic** reach the flash more reliably: a failed write is retried a minute later; a clock behind
  (a router without a battery before its time sync) no longer zeroes the month.
- **TTL rules set outside MedveModem** are found in sets too (`oifname { "wwan0", "usb0" }`); a value from a variable is
  no longer shown as «TTL 0».
- Fixes from two external audits of r36: a buffer overrun on repeated modes in a request, eSIM under ModemManager,
  MBIM DNS, temporary files, the FM350's redial after a mode change tied to its modem.
- The note in «MedveModem update» rewritten.


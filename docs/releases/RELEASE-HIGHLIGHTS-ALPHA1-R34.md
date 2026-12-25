# MedveModem 0.16.0 Alpha 1 r34 — Release Highlights

## 0.16.0-alpha1-r34


- **USSD says why it failed:** a SIM registered for SMS only (an FM350 can be) is told at once instead of waiting for a
  timeout; with no answer on LTE the page says a USSD goes through 3G and the network did not answer there; when a USSD on
  LTE broke the connection before, the service asks first. "Balance" no longer shows as a balancing label; the bot names
  the codes in Russian.
- **Native MBIM on OpenWrt 25.12 without DNS:** the modem's interface got an address but not the network's DNS servers
  (umbim on 25.12 passes them only with dhcp=1). The service adds them itself, from the connection log or over AT
  (`AT+CGCONTRDP`), event "mbim-dns".
- **The network mode under ModemManager stays:** OpenWrt's interface wrote its own mode ("any") at every connect and the
  chosen 4G/3G was lost. The mode is now kept in the interface's settings and written again when lost; if the interface
  still put back its own, the page says the change did not stay.
- **Bands through ModemManager are checked:** read back after the write; if the modem kept its old ones, one more try, then
  a refusal with the reason and a rollback.
- **A modem on the service's AT port keeps its modes and bands** after a reconnect: the choice is written again.
- **FM350:** the band write (GTACT) is read back; a 4G-only module offers no 5G.
- **Cell lock for the EP06 and T99 under ModemManager** over the service's AT port; the modem page shows the lock whatever
  card is open (the T99's disappeared).
- **eSIM on a modem ModemManager holds over QMI** (T77): the profiles are read while ModemManager lets go of the modem for a
  couple of minutes, on the user's confirmed button; "chip unreachable" instead of "no chip".
- **Cell and band events** are no longer labelled USB.
- **For the bench:** `medvemodem-baseline` (memory, CPU, mmcli and AT calls a minute, connect and radio restart times,
  before and after the core split), `medvemodem-stand radio <id> --yes` (a band off and back, a radio restart),
  `mm-ussd-check.sh` (can the SIM do USSD and through what).
- **Checks:** the suite runs in parallel (at most 7 minutes), the engine is checked with LeakSanitizer after hundreds of
  reads, every field reply of a modem also runs in six broken shapes (SIMCom took letters for a PCI: fixed).

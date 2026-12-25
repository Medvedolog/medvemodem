# MedveModem 0.16.0 Alpha 1 r36 — Release Highlights

## 0.16.0-alpha1-r36


- **FM350 stays in «4G only»:** the mode change drops the session and the service dials it again. The one try two
  seconds later met a busy service (another modem's recovery, a ModemManager read) and gave up, so the change was
  rolled back after 120 s without internet. The service now asks again every 3 s for a minute.
- **A USSD on LTE that cost the modem its network** (the fallback to 3G landed on a network that refuses the SIM: a
  T99W175 on Beeline stayed «emergency only» on another operator's 3G): the service turns the radio off and on, then
  reboots the modem. The refusal is kept by SIM for 30 days, through reconnects and router reboots: the next USSD on
  LTE waits for a confirmation. A USSD that keeps the registration clears it.
- **A modem is no longer switched off when its interface goes down:** the service adds `disable_modem '0'` to its
  ModemManager interfaces.
- **Updates from LuCI:** one channel, the public releases with their pre-releases. The bench channel is gone (it asked
  a private repository and always read «Not Found» on a router).
- «The helper could not add the route» is logged once, not every 10 s while ModemManager connects the modem.


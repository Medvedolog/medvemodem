# TD Tech MT5700M-CN

[← Modem Zoo](../README.en.md) · [Русский](tdtech-mt5700.md) · **English**

> **Status:** `reference-unvalidated` for MedveModem: no profile yet, nothing tried on our bench. HiSilicon Balong, a
> Huawei-style AT dialect.

From a field implementation that runs on real hardware (read 2026-12-22); behaviour only.

- **USB:** `3466:3301`, CDC-NCM. The vendor id is not Huawei's `12d1`, so the `huawei` profile does not match it. Other
  compositions of the same vendor id (ECM, RNDIS) exist; their product ids are not recorded here.
- **AT:** one port, the «PC UI» interface, `bInterfaceProtocol` 0x12 (ttyUSB1 in the stock composition). The others are
  diagnostics and GPS. Find it by the descriptor, never by the tty's number.
- **Data:** the modem runs a DHCP server and sends router advertisements on the NCM link: a plain DHCP interface.
- **Dial:** the modem dials by itself. `AT^SETAUTODIAL` holds a **persistent** «connect on context 1 with this APN» and
  the firmware dials again after a radio cycle or lost coverage. `AT^NDISSTATQRY?` reads the state, `AT^NDISDUP=1,1`
  connects, `=1,0` ends.
- **Reads used there:** `AT^MONSC` (serving cell), `AT^LENDC?` (EN-DC), `AT^EONS=1` (operator name), `AT+CGPADDR=1`.

| Command | Risk |
|---|---|
| `AT^NDISSTATQRY?`, `AT^MONSC`, `AT^LENDC?`, `AT^SETAUTODIAL?` | **READ** |
| `AT^NDISDUP=1,<0/1>` | **MUTATING**: the session |
| `AT^SETAUTODIAL=...` | **MUTATING**, kept in the modem over a restart |

Before a profile: real answers of these reads for the parsers' tests, and `option` bound to `3466:3301`.

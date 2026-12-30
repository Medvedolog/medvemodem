# Fibocom FM350 / RW350 family

[← Modem Zoo](../README.en.md) · [Русский](fibocom-fm350.md) · **English**

> **Status:** `multi-source-field-rich` · MediaTek family, not interchangeable with Qualcomm FM160 or Intel-XMM L860.

## USB versus PCIe

QModem records:

- USB FM350/FM350R → **RNDIS**;
- PCIe FM350/FM350R → **MBIM**.

a field report's tested USB `0e8d:7126/7127` units report `GTUSBMODE` compositions 40/41, both RNDIS-oriented, and use a dedicated `fibocom` netifd protocol instead of pretending the USB path is QMI/MBIM. other scripts routes the same IDs through its hostless/“ECM” connection path; keep that as a source-specific stack label rather than rewriting the other evidence.

other scripts's historical table labels those IDs `xmm` and contains tty hints, but that label is historical stack terminology, not proof that FM350 is an Intel XMM modem. FM350 itself is MediaTek.

## GTACT is the center of radio control

`AT+GTACT=?` is unusually valuable because it describes the actual capability of the attached firmware. a field report uses it to distinguish 5G-capable FM350 from FM350-GL-16/RW350-GL-16 variants that can share IDs but have no NR bands.

Current documented RAT values include:

- 1 = UMTS;
- 2 = LTE;
- 4 = LTE/UMTS;
- 10 = Automatic;
- 14 = NR;
- 16 = NR/WCDMA;
- 17 = NR/LTE;
- 20 = NR/WCDMA/LTE.

Do not infer NR support from the model string alone.

## Important failure mode: IP up, traffic dead

A successful `GTACT` write does **not** mean a healthy session. Field tests show a band change can leave the interface registered and still holding its IP while actual traffic is dead.

The appropriate recovery is **interface reconnect / PDP re-dial**, not automatically rebooting the modem.

That observation belongs in Zoo because a health checker that only tests “interface has IP” will miss it.

## QModem over USB: the x.x.x.1 gateway, and upstream #198

**Our bench (2026-10-21), FM350 over USB/RNDIS under QModem:** QModem's `ip_change_fm350` (`modem_dial.sh`) sets the
interface static with the first host of the address's /24 as the gateway. The modem never answers that address; the
RNDIS queue hangs (`NETDEV WATCHDOG`), USB resets follow, the AT port goes and comes back, QModem dials again — the
«storm». The engine dials the FM350 with an on-link default route (profile `addressing.gateway`) and the same modem is
stable. From r82 our QModem build sets that line to `gateway="0.0.0.0"` (on-link).

**Upstream [FUjr/QModem#198](https://github.com/FUjr/QModem/issues/198)** «FM350-GL频繁掉线» (2026-04-11, H29K board,
MediaTek, USB FM350-GL, `driver:rndis`): drops that clear by themselves, the SIM shown missing and the module
«disabled» during a drop, `at port response unexpected` every ~5 s; changing `pdp_index` did not help. The log quoted
there passes the same code path: `ip changed from ,10.111.39.94 to ,10.234.36.42`, `ip_change_fm350`,
`set interface 4_1 to 10.234.36.42`. A contributor put it down to the H29K's power; the maintainer closed it «not
planned» on 2026-07-27 (SIM and AT port lost together read as power or USB re-enumeration) and asked for dmesg/logread
around a drop, the USB topology and AT port tests. No kernel log was posted, so whether `NETDEV WATCHDOG` was there is
unknown. Our reading (an inference, not proven on their board): the SIM and AT port vanishing together is what a USB
reset does, and our storm has the same shape on stable power — the guessed gateway is a cause to rule out before power.
Upstream has no issue or fix for the gateway itself.

## Contexts, IMS and 5G SA (a field report, 2026-12-22; not our bench)

China Unicom, firmware 81600.0000.00.29.23.22, `0e8d:7127`:

- **5G SA needs an APN in the context.** Context 0 with an empty APN works on LTE (the attach brings one) and is refused on
  SA: `+CME ERROR: 5841`, 5848 on the first boot. A wrong operator's APN: 5847.
- **cid 1 can be the IMS (VoLTE) profile** (`+CGDCONT: 1,"IPV4V6","ims"`). A data dial on cid 1 overwrites it;
  `AT+CGDCONT=1` gives the factory profile back. The report dials data on **cid 5** with an explicit APN: up on LTE and SA,
  IPv4 and IPv6. The RNDIS device carries whichever context is active. MedveModem dials cid 1; the choice waits for a
  bench read (`AT+CGDCONT?`, `AT+CGACT?`, `AT+CGCONTRDP`).
- **`+CGEV` for another cid is not our loss:** the IMS context comes and goes on its own.
- **`0e8d:7101` is an FM350 after a power sag:** it enumerates again with this id and no usable ports; a power cycle of the
  modem brings 7127 back. Look at the power supply, not at the SIM or the operator.
- The MTU the network gave is in `AT+CGCONTRDP`; read it by its place in the line, not as the last number.

## FCC unlock

other scripts contributes a useful FM350-specific recipe absent from the first Zoo draft:

- `AT+GTFCCLOCKGEN` obtains a challenge;
- the stack combines it with its vendor hash and derives a response;
- `AT+GTFCCLOCKVER=<response>` submits the response;
- `+GTFCCLOCKVER: 1` is treated as successful unlock.

This is a radio-enable capability, not a generic polling command, and should eventually belong to the resolved owner backend. A separate Telegram field recipe gives `AT+GTFCCLOCKMODE=0` as a persistent FCC-lock disable followed by reboot/replug; this is **high-risk persistent configuration**, not part of the normal unlock sequence.

## SIM / eSIM / SMS / USSD

- eUICC is field-confirmed on `0e8d:7127`;
- `GTDUALSIM` + `SIMTYPE?` are used for slot/type handling;
- SMS remains an AT-service concern behind the common broker;
- USSD on tested `0e8d:7126/7127` is explicitly recorded as **unsupported in practice**: the firmware advertises `+CUSD`, but extensive tests produced no usable response.
- **Our bench, 2026-10-26** (OPi Zero 3, 25.12, firmware 81600.0000.00.29.24.02, Beeline): `*110*10#` over the engine's AT port
  (ttyUSB7) — no answer from the network in 40 s. The profiles now carry `hints.ussd: unsupported`: the engine refuses at
  once and the modem page hides the USSD block.

### eSIM (eUICC) over AT

In the USB fibocom/RNDIS composition there is no `cdc-wdm` node: the eUICC is reachable only through AT logical channels (`+CCHO/+CGLA/+CCHC`). Field work (a field report esim.sh / esim-apdu-bridge.sh, v3.2.2, 2026-07..09) established:

- **one port of several.** Only one tty accepts `AT+CCHO` and its number changes on re-enumeration; the other ports answer `AT` but swallow CCHO without any reply. Find it with a short CCHO probe over this modem's own ports (never a neighbour's: a single-SIM SIM7600 once "got" the eSIM of an FM350 next to it), excluding a port used for dialling.
- **bare channel number.** CCHO answers `1`, not `+CCHO: 1`.
- **CGLA length in hex characters** (27.007); a byte count gets no answer.
- **leaked channels.** A killed operation leaves its channel open; then CCHO is unanswered on every port and the modem looks eSIM-less. `AT+CCHC=1..4` recovers it without a power cycle.
- **lpac's own AT driver stalls** on long CGLA chains (download stops at exactly 240 s). What works: lpac with `LPAC_APDU=stdio` and a bridge doing short exchanges. lpac **2.3.0's stdio driver is broken** (fixed upstream after that release).
- **port contention.** Metrics polling and the fibocom dialer use the same tty; with an empty eUICC the dialer retries every ~70 s and starves a download. Arbitrate per port (lease) and pause the dialer for the operation.
- **slow card.** A download may take ~10 minutes.
- **after enabling a profile** FM350 handles REFRESH itself (no `CFUN` reset, unlike SDX55); a SIM slot switch re-enumerates and resets the band mask.
- PCIe FM350 is recorded by QModem as MBIM; eUICC access over MBIM there is not field-verified. QModem has no eSIM support; its menu lists `AT+GTESIMCFG=0,0,0` ("Unlock ESIM") with undocumented semantics.

MedveModem implements this as the engine's AT bridge with a per-attachment eUICC port probe (docs/ESIM-INTEGRATION.md). Commands and risks: [AT-COMMANDS](../AT-COMMANDS.en.md), script card *esim.sh / esim-apdu-bridge.sh* in SCRIPTS.

## Known AT command corpus

| Command | Category | Risk | Purpose | Source |
|---|---|---|---|---|
| `AT+GTACT?` | radio.mode_band | **READ** | Read RAT/preference/band selection. | a field report/QModem |
| `AT+GTACT=?` | radio.capability | **READ** | Read accepted RAT and UMTS/LTE/NR band values; used to distinguish 5G-capable and GL-16/RW350 4G-only variants sharing IDs. | a field report FM350 |
| `AT+GTACT=<rat>[,<pref1>,<pref2>[,<bands>]]` | radio.mode_band | **MUTATING** | Change RAT and/or bands. Field tests show active PDP may become dead while IP remains assigned; reconnect is required. | a field report FM350 |
| `AT+GTCCINFO?` | cell.telemetry | **READ** | Serving and neighbour-cell/carry information for FM350 family. | a field report/QModem |
| `AT+GTCAINFO?` | radio.ca | **READ** | Carrier aggregation information where supported. | QModem Fibocom wrappers |
| `AT+ETHERMAL?` | hardware.temperature | **READ** | Temperature/thermal report used in current FM350 template. | a field report FM350 templates |
| `AT+GTUSBMODE?` | transport.composition | **READ** | Read USB composition. Tested FM350 USB reports modes 40/41. | a field report/QModem |
| `AT+GTUSBMODE=<mode>` | transport.composition | **HIGH** | Change Fibocom USB composition; model-generation-specific and can re-enumerate. | QModem Fibocom wrappers |
| `AT+GTDUALSIM?` | sim.switch | **READ** | Read active SIM slot on tested FM350. | a field report/QModem |
| `AT+GTDUALSIM=<slot>` | sim.switch | **MUTATING** | Switch SIM slot where supported. | QModem/a field report |
| `AT+SIMTYPE?` | sim.type | **READ** | Distinguish physical USIM/eSIM on tested FM350 slot implementation. | a field report quirks/simslot |
| `AT+ICCID` | sim.iccid | **READ** | Read ICCID. | a field report/QModem |
| `AT+GTPKGVER?` | identity.firmware | **READ** | Read Fibocom firmware package version. | a field report FM350 templates |
| `AT+CUSD=?` | ussd | **READ** | Firmware advertises CUSD capability on tested FM350, but that does not imply working supplementary services. | a field report field test |
| `AT+CUSD=1,<code>[,<dcs>]` | ussd | **UNSUPPORTED OBSERVED** | Exhaustively field-tested on 0e8d:7126/7127 without useful response; retained to document the failure mode. | a field report quirks |
| `AT+GTFCCLOCKGEN` | radio.fcc | **READ** | Request FCC unlock challenge. | other scripts create_hostless.sh |
| `AT+GTFCCLOCKVER=<response>` | radio.fcc | **MUTATING** | Submit derived FCC unlock response. | other scripts create_hostless.sh |


## Our bench, 2026-11-16 (FM350-GL over USB, RNDIS 0e8d:7127, idle LTE)

Answers on the AT port (interface 6, /dev/ttyUSB3, about 37 ms each). The cell id and TAC are written as `<ci>`/`<tac>`.

- `AT+GTPKGVER?` → `+GTPKGVER: "81600.0000.00.29.24.02_F27"` (ATI: `81600.0000.00.29.24.02`).
- `AT+GTACT=?` → RATs `(1,2,4,10,14,16,17,20)`; LTE `101…171`: B1, 2, 3, 4, 5, 7, 8, 12, 13, 14, 17, 18, 19, 20, 25, 26,
  28, 29, 30, 32, 34, 38, 39, 40, 41, 42, 43, 46, 48, 66, 71; NR `501…5079`: n1, 2, 3, 5, 7, 8, 20, 25, 28, 30, 38, 40,
  41, 48, 66, 71, 77, 78, 79 — the 5G FM350-GL, not the -16 variant without NR.
- `AT+GTCCINFO?`, idle (band and bandwidth empty: the modem gives them in connected mode only):
  `1,4,250,99,<tac>,<ci>,525,135,,,15,41,41,31` — serving LTE, EARFCN 525 (B1), PCI 135, SINR 15, RSRP idx 41 = −100 dBm,
  RSRQ idx 31 = −4.5 dB; neighbours `2,4,,,FFFF,00FFFFFFF,1301,389,,30,30,17` (B3, −111 dBm, −11.5 dB) and
  `…,1301,232,,24,24,52`. The engine's parser (src/radio.c, cells_gtcc) reads this layout as it is.
- `AT+ECELL` (MediaTek's): `+ECELL: 2,7,"<ci>","<tac>",250,99,135,41,24,-400,-32,,,,1,525,7,"00FFFFFFF","FFFF",,,389,30,17,-444,-46,,,,,1301`.
  The first field is the number of cells; each cell then has 15 fields: RAT (7 LTE), cell id, TAC, MCC, MNC, PCI, RSRP
  index, RSRQ index, **RSRP in ¼ dBm** (−400 = −100 dBm), **RSRQ in ¼ dB** (−32 = −8 dB), **TA**, three more fields,
  EARFCN. TA is empty in idle: it exists only with an RRC connection, so an antenna page has to hold the data link busy to see it.
  The serving cell's 4th extra field was `1`, a neighbour's empty. The ¼-dB RSRP is finer than GTCCINFO's 1 dB:
  useful for an antenna page where single decibels matter.

## Historical port observations

- `0e8d:7126`: historical AT/SMS hint `ttyUSB1`;
- `0e8d:7126`, a tester's FM350-GL-00 on firmware 29.24.02 F32 after `AT+GTUSBMODE=40` (2026-11-19, OrangePi Zero3,
  OpenWrt 25.12): 1.0/1.1 RNDIS, 1.2 AP, 1.3 ADB (no driver, adbd offline), 1.4 MD AT, 1.5 MD META, 1.6 NPT, 1.7 Debug;
  option takes 1.2/1.4–1.7 as ttyUSB0–4 and only **1.4 (ttyUSB1)** answers AT. The profile's inherited interface 6 (MD AT
  of 7127) is NPT here and silent: the dial failed «AT+COPS?: no answer» until `at_interface_numbers: [4]`. GTACT=20,6,3,0
  survives replugs and reboots on this firmware.
- `0e8d:7127`: historical AT/SMS hint `ttyUSB3`.

They are not stable port roles.

## Family boundary

Do not inherit FM350 `GTACT`/RNDIS behavior to FM160 merely because both say Fibocom. FM160 is a Qualcomm generation with a different transport model.

## Telegram field evidence — 2024–2026 exports

- a router maker's firmware test hardware on firmware `8C4A103C HP 29.24.02 5052` was observed with `GTUSBMODE=40/41` switching between `0e8d:7127/7126`. In each observed composition control/AT/SMS shared one ACM endpoint (historical hints ttyACM3/ttyACM1), which is direct evidence for central port arbitration rather than independent pollers.
- Repeated a router maker's firmware reports say USSD could not be made to work on tested FM350. This remains firmware/test-scope evidence, not a vendor-wide specification.
- A community `fm350_antenna_scan.sh` PoC uses `AT+GTRXPATHEN=<rat>,1/2/4/8` to isolate RX paths, reads `CESQ` / `GTCCINFO`, and restores mask `15` via an exit trap. Because it actually disables receive paths, Zoo classifies it as an Expert session-affecting diagnostic.
- Community HSPA parser work, later edited by a router maker's firmware, uses `CESQ` with RSCP `raw-120` and Ec/No `raw/2-24`; it was still explicitly awaiting wider field verification.
- The Telegram FCC challenge/response recipe matches other scripts's independent `GTFCCLOCKGEN` / `GTFCCLOCKVER` implementation.

See [Telegram field notes](../TELEGRAM-FIELD-NOTES.en.md) for message IDs and confidence labels.

<!-- 4pda-field-2026-10-15:start -->
## Что сообщают о модели на 4PDA

**Reference only.** Original Russian observations from user-provided HTML archives. Message numbers refer to the local archive. No new presets or AT operations are enabled. [All reports and SHA256 checksums](../4PDA-FIELD-NOTES.en.md).

- **`4PDA-1057776-9505`** (опасно): После GTUSBMODE=40 пользователь получил только META+DEBUG без доступного AT-порта. **MedveModem:** При смене режима можно потерять AT-порт. Автоматический переход в режим 40 запрещён. [Тема на 4PDA](https://4pda.to/forum/index.php?showtopic=1057776).
- **`4PDA-1057776-9507`** (опасно): Тот же автор подтвердил, что при META+DEBUG и отсутствии AT-порта помогла перепрошивка. **MedveModem:** Восстановление требует проверки совместимости прошивки и резервной копии. Нельзя циклически переключать режимы командами AT. [Тема на 4PDA](https://4pda.to/forum/index.php?showtopic=1057776).
- **`4PDA-1057776-4745`** (чтение): OpenWrt 23.05.5 на Beeline Turbo+: после перезагрузки при том же SuperSpeed RNDIS устройство видно, но AT/интернет не работают; после физического переподключения работают. В проблемном состоянии интерфейс USB If#4 без драйвера, после переподключения занят option. Отдельно отмечены нагрев до 75°C и исчезновение USB-модемов до снятия питания роутера. **MedveModem:** Различайте холодный запуск и перезагрузку. Проверяйте привязку драйвера к каждому интерфейсу, сохраняйте вывод lsusb -t и события netifd. Нет доказательств, что причина только в нагреве. [Тема на 4PDA](https://4pda.to/forum/index.php?showtopic=1057776).
- **`4PDA-1057776-7043`** (чтение): Huasifei WS1208v2/OpenWrt: после GTDIPCMODE=3,1,1,1,3,15, GTUSBMODE=41 наблюдал 0e8d:7127, семь ttyUSB и AT на ttyUSB3; сеть показывала IP и метрики, но трафик не шёл ни со сторонними скриптами, ни на OpenWrt 24.10.0 с двумя вариантами управляющих пакетов. **MedveModem:** Наличие IP-адреса ещё не гарантирует доступ в интернет. Проверьте маршрут, DNS, ответы ICMP по IP и передачу данных через PDP. Решение пока не подтверждено. [Тема на 4PDA](https://4pda.to/forum/index.php?showtopic=1057776).
- **`4PDA-1057776-1734`** (запись): После обновления до 81600.0000.00.29.23.16 роутер не обнаруживал модем; после AT+GTUSBMODE=41 определение и связь восстановились. **MedveModem:** В профиле сохранить версию прошивки, способ подключения и PID до и после изменения режима. Не отправлять команду автоматически. [Тема на 4PDA](https://4pda.to/forum/index.php?showtopic=1057776).

<!-- 4pda-field-2026-10-15:end -->


## Field incidents

**External field reports / source comments, not MedveModem bench verification.** No recipe below is enabled in runtime profiles.

### fm350-radio-dead-after-cfun

**Observation:** FM350 retained AT replies but CSQ=99,99 and radio stayed dead after CFUN=1,1; only physical USB power-cycle revived it.

- **Scope:** models=FM350-GL; usb_ids=0e8d:7126, 0e8d:7127
- **Type / confidence:** `recovery-hazard` / `external-field-report`
- **Regression contracts:** live AT does not imply healthy radio; no blind repeated CFUN for CSQ=99,99
- **Safety:** USB hard power only after port capability proven, external power and operator approval.

### Composition and boot-mode recipes (reference only)

Exact operation stages, exit checks and prerequisites: [composition matrix](../COMPOSITION-AND-BOOT-MODES.en.md).

- **`fm350-usb-gtusbmode-40-41`** — `COMPOSITION_MUTATION`; USB FM350/RW350, MediaTek control, observed 0e8d:7126/7127 → USB RNDIS (not PCIe MBIM); explicit approval required; Upstream 7127 profile states +GTUSBMODE: 41; not enough evidence for a universal numeric mode switch table.

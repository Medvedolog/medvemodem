# Foxconn T77W968 / Dell DW5821e family

> **Status:** `multi-source-reference` · Qualcomm Snapdragon X20 / LTE Cat.16 family.

This family supports both QMI and MBIM and has its own Foxconn AT semantics. It must not be treated as a smaller T99W175.

## Identity / variants

Current sources associate this command family with Dell/Foxconn identities including:

- `413c:81d7` — Dell DW5821e;
- `413c:81e0` — Dell DW5821e eSIM;
- `0489:e0b4` / `0489:e0b5` — Foxconn IDs in current another modem manager profiles.

other scripts tables also group `1bc7:1910/1911` with this broad family/AT heritage; OEM naming must be treated cautiously.

## QMI / MBIM / ECM

QModem explicitly records T77W968 modes:

- QMI;
- MBIM.

a field report's profile determines the live transport from the bound driver:

- `qmi_wwan` → QMI;
- `cdc_mbim` → MBIM;
- `cdc_ether` → ECM.

That live-driver evidence is stronger than fixed tty numbering. Historical a router maker's firmware user reports also show why the distinction matters: some T77W968 setups came up in MBIM while others were later observed in QMI after stack changes; the Zoo records capability and observed composition rather than declaring one universal default.

## FCC unlock

Affected Dell/Foxconn variants may need Foxconn FCC authentication before radio enable.

- with ModemManager owner: MM FCC unlock hook;
- with direct owner: QMI FCC operation;
- do not race both.

## Known AT command corpus

| Command | Category | Risk | Purpose | Source |
|---|---|---|---|---|
| `AT+TEMP` | telemetry | **READ** | Read temperature on firmware that supports +TEMP. | a field report 413c81d7 profile |
| `AT^TEMP?` | telemetry | **READ** | Read PA/TSENS/XO temperature sensors. | a field report 413c81d7 profile |
| `AT^CA_INFO?;^DEBUG?` | telemetry | **READ** | Combined CA and serving/secondary-cell diagnostics. | a field report 413c81d7 profile |
| `AT^VERSION?` | identity | **READ** | Read full firmware version. | a field report 413c81d7 profile |
| `ATI` | identity | **READ** | Generic identity/revision fallback. | a field report 413c81d7 profile |
| `AT+GSN` | identity | **READ** | IMEI. | a field report 413c81d7 profile |
| `AT+CIMI` | sim | **READ** | IMSI. | a field report 413c81d7 profile |
| `AT+ICCID` | sim | **READ** | ICCID. | a field report 413c81d7 profile |
| `AT^SLMODE?` | radio.mode | **READ** | Read RAT mode. T77W968 encoding differs from SDX55/T99W175. | a field report _foxconn_t77w968 |
| `AT^SLMODE=1,4` | radio.mode | **MUTATING** | Auto on T77W968. | a field report _foxconn_t77w968 |
| `AT^SLMODE=1,14` | radio.mode | **MUTATING** | WCDMA-only on T77W968. | a field report _foxconn_t77w968 |
| `AT^SLMODE=1,30` | radio.mode | **MUTATING** | LTE-only on T77W968. | a field report _foxconn_t77w968 |
| `AT^SLMODE=1,35` | radio.mode | **MUTATING** | WCDMA+LTE on T77W968. | a field report _foxconn_t77w968 |
| `AT^SLBAND=?` | radio.band | **READ** | Read supported LTE band set from current firmware. | a field report _foxconn_t77w968 |
| `AT^SLBAND?` | radio.band | **READ** | Read enabled/disabled WCDMA/LTE bands. | a field report _foxconn_common1 |
| `AT^SLBAND=LTE,2,<bands>` | radio.band | **MUTATING** | Replace LTE enabled-band set. | a field report _foxconn_common1 |
| `AT^ULCA?` | radio.ulca | **READ** | Read uplink carrier aggregation state. | a field report _foxconn_t77w968 |
| `AT^ULCA` | radio.ulca | **MUTATING** | Enable ULCA. No reliable disable form was found in the cited field corpus. | a field report _foxconn_t77w968 |
| `AT^GETLTECAT?` | radio.capability | **READ** | Read LTE category; cited profile notes Cat.16 on T77W968. | a field report _foxconn_t77w968 notes |


## Family-specific traps

### SLMODE encoding
T77W968 uses:

- `1,4` → Auto;
- `1,14` → WCDMA;
- `1,30` → LTE;
- `1,35` → WCDMA+LTE.

These values are not T99W175 masks.

### Band control
`AT^SLBAND=?` discovers the supported set from the actual firmware. `AT^SLBAND?` reads enabled/disabled bands. `AT^SLBAND=LTE,2,<bands>` changes the LTE enabled set.

### ULCA
The field corpus establishes `AT^ULCA?` and `AT^ULCA` (enable). It does not establish a reliable disable form, so Zoo does not invent one.

A live DW5821e (MBIM, firmware T77W968.F1.0.0.5.2.GC.013, 2026-12-24) answers the read with one bare line, `ULCA is enabled`, then
`OK`. The answer of a modem with it off has not been seen. Enabled does not mean in use: the same modem uploaded 4.3 Mbit/s that
day and up to 17.5 Mbit/s the day before; the cell decides.

### Telemetry
The current another modem manager profile parses `AT^CA_INFO?;^DEBUG?` for serving and secondary carriers, PCI, EARFCN, RSRP/RSRQ/RSSI/SINR, RI, CQI, Tx power and antenna-chain data, with WCDMA fallbacks.

### No cell lock (the owner's bench, 2026-12-02)
`AT^LTE_LOCK=?` and `AT^LTE_LOCK?` answer `ERROR` on the owner's T77W968 (QMI, connected): the T99W175's cell-lock
command is not on the X20 firmware. QMI has no cell-lock message, and writing the lock list into the modem's NV
over DIAG is not done. The engine offers no cell lock on this family (`cell_lock_rats` absent); modes and LTE bands only.

Checked again 2026-12-16 (the owner: «покури в MBIM и QMI»), against libqmi 1.35.2 and libmbim 1.31.2 headers (Ubuntu
packages) and another modem manager 4.2.4:
- QMI NAS has no cell or EARFCN lock: `set_system_selection_preference` takes modes, LTE and NR5G SA/NSA band masks,
  acquisition order and network selection (a PLMN), nothing finer; `network_scan`/`force_network_search` only search.
- The Foxconn QMI service (`QMI_SERVICE_FOX`) has one message, `get_firmware_version`.
- MBIM (basic connect, MS basic connect extensions, QDU, Intel and Quectel services) has no cell lock; the Intel AT
  tunnel is the XMM's (L850/L860), not the X20's. QMI over MBIM carries the same QMI, so the MBIM composition adds nothing.
- The colleagues' T77W968 profile writes modes, bands and ULCA only; no cell lock either.
- What remains possible: one LTE band (already offered) and a manual PLMN. A real lock would be the Qualcomm EFS/NV over
  DIAG: undocumented, persistent, not done.
- Left to read on the bench (read-only): `AT+CLAC` (the firmware's own command list), `qmicli -p -d /dev/cdc-wdmN
  --get-service-version-info` and `--nas-get-supported-messages` (a vendor service or message beyond libqmi's).

## eSIM slot of the DW5821e-eSIM (`413c:81e0`), the owner's bench 2026-11-25

- QMI composition, firmware `T77W968.F1.0.0.5.2.GC.013.050`, carrier config `GCF`: ModemManager lists one slot
  (`sim slot paths: slot 1 … (active)`), and `qmicli -p --uim-get-slot-status` reports **1 physical slot**, a UICC,
  `Is eUICC: no`. Neither ModemManager nor QMI UIM shows the eUICC, so no slot picker and the eSIM check reads «no chip»
  (it asks through the active slot, a MegaFon SIM).
- another modem manager's field notes (docs/subsystems/sim-slots.md, read 2026-11-25): on this family the slots are AT-only:
  `AT^switch_slot?` answers «SIM1 ENABLE»/«SIM2 ENABLE», `AT^switch_slot=0/1` switches in a second; `mmcli
  --set-primary-sim-slot` drops the MBIM session and the module leaves USB for 1.5-2 min; asked only on an AT port
  ModemManager does not use. Since r30 a modem MedveModem holds gets the slot picker by `AT^SWITCH_SLOT` (profile `sim_slots.via: foxconn`, src/mgr_simslot.c); the owner's GCF firmware answers the switch with an ERROR, which the page says as the firmware's refusal. To check on
  our bench: `AT^SWITCH_SLOT?` answers in the modem's AT console; `AT^SWITCH_SLOT=1` was refused as a hazard until
  2026-11-25, now the console asks first (the link drops, the slot stays chosen; `=0` goes back).
- The owner's bench, 2026-12-15 (r56, the same GCF firmware): `AT^SWITCH_SLOT?` «SIM1 ENABLE», `AT^SWITCH_SLOT=?`
  «<0,1>», `AT^SWITCH_SLOT=1` «+CME ERROR: operation not supported»; `AT^MCFG=?` lists one configuration only
  (`0,GCF`); QMI UIM still one physical slot, `Is eUICC: no`. The firmware knows the command but has no second slot to
  switch to: the eUICC is out of reach of any software path (ours or a colleague's, which also switches first and reads
  after). Reading the active slot (r57) cannot find it; only another firmware or carrier configuration could.
- Where the eSIM mode lives (1alessandro1/DW5821e-T77W968-documentation, read 2026-12-15): not in the firmware image but
  in the module's EFS/NV. «Turning the eSIM variant into the non-eSIM one»: `AT^FASTBOOT`, then `fastboot erase efs2`,
  which restores the EFS from `foxnv`, holding a non-eSIM EFS; or restoring a non-eSIM module's xqcn. Back: restoring
  the eSIM variant's xqcn (`xqcn/dw5821e-esim_ORI.xqcn` there) with QPST. A flashing guide that erases `efs2` or loads a
  generic T77W968 NV makes an `81e0` module a non-eSIM one with its USB ID kept: the likely cause on the owner's unit,
  which was flashed by such a guide. An xqcn of another unit carries that unit's IMEI and RF calibration: back up the
  module's own xqcn first, and restore only what concerns the eSIM where the tool allows. Not checked on our bench.
  Field data points: a DW5829e-eSIM lost its eSIM mode after the Dell update to T77W968.F2.0.0.1.0.GC.002 (Dell community);
  F1.0.0.5.2.GC.013 is the firmware the DW5821e-eSIM Linux guides and MikroTik's list name.

## Provenance

- a field report: current profile, band/mode/telemetry logic;
- QModem: QMI+MBIM model evidence;
- other scripts/another modem manager: historical IDs/port observations and MM-oriented bring-up;
- ModemManager/libqmi: owner-aware FCC path.

## Telegram field evidence — firmware profiles, transport rebinding and RFNV

- A a router maker's firmware recipe scoped to **F1.0.0.5.2** uses `AT^MCFG?` / `AT^MCFG=?` to inspect firmware profiles before any profile selection. Numeric profile IDs are firmware-specific.
- The same field recipe documents active RFNV `/nv/item_files/rfnv/00028874` and stock 2-antenna / 4-antenna variants. This is retained as destructive Expert/recovery knowledge; the calibration blobs themselves are deliberately not copied into Zoo.
- A real `413c:81d7` kernel log shows `cdc_mbim` binding first, then unregistering and being replaced by `qmi_wwan`; `cdc-wdm0`, `wwan0` and `ttyUSB0..3` are recreated around that transition. Live driver state therefore outranks assumptions derived from customer/setmode alone.
- other scripts's hotplug description explicitly stops/restarts `smstools3` so a COM port is not left held across replug — a concrete example of why serial leases must survive frontend/process boundaries.
- Customer 2 + setmode 2 is repeatedly associated with visible serial ports on some USB setups, but an internal-M.2 report behaves differently. Treat customer/setmode as bus/board/firmware-scoped.
- A later F2.0xx two-antenna report is intentionally kept **experimental**: downgrade and RFNV replacement efficacy were not established.
- One separate field report reproduced a lifecycle failure after `AT^RESET`: the T77 rebooted, radio/cell telemetry returned, but the network interface did not. This is only a single-device incident, but it is a useful recovery invariant — successful AT/registration telemetry is not proof that WDM/netdev ownership and the data session recovered.

See [Telegram field notes](../TELEGRAM-FIELD-NOTES.md) for provenance.

## 4PDA, WH3000 Pro thread, read by the owner 2026-12-01: DW5821e-eSIM in the internal M.2, OpenWrt 25.12.4

- **Confirms H10 with exact IDs:** the DW5821e-eSIM boots into fastboot as `413c:81e1` on every power-up in the board's
  M.2 (pin 67 grounded), and `fastboot reboot` brings it up as its working `413c:81e0` (the owner's own bench T77 is an
  `81e0`). Over a USB adapter the same module boots normally. A DW5829e pairs `81e5` (fastboot) with `81e6` (working), which
  agrees with our rule that `81e6` is never a loader.
- **Kapton over pin 67** is the hardware fix; here the taped module would not seat in the slot, hence the software exit.
- **The exit:** a USB hotplug script runs `fastboot reboot` on `81e1` (2 s after it appears), and `ifup` of the modem's
  interface 8 s after `81e0`. fastboot for aarch64/musl from Alpine (`android-tools-fastboot` 35.0.2 with `libfmt.so.11`;
  OpenWrt ships none). Power-on to internet without a hand: 1-1.5 min.
- **Second fault, data without traffic:** registered with an address, RX 0 and `NETDEV WATCHDOG … transmit queue timed out`
  while ModemManager and `proto mbim` (umbim) both used `/dev/cdc-wdm0`. The author removed ModemManager and kept
  `proto mbim`. That is the two-owners case MedveModem exists for (one owner per modem): here the watchdog line is a
  symptom of the second owner, not of a hung driver, so a USB reset does not cure it.
- **In MedveModem (R14, 2026-12-01):** `src/mgr_fastboot.c` sends the fastboot `reboot` over usbfs itself (the ff/42/03
  interface's bulk endpoints: write `reboot`, read `OKAY`), no fastboot binary; on by default (`core.fastboot_exit`), at
  most 3 tries a port, told in the journal (`fastboot-exit`), the system log and the bot.

<!-- 4pda-field-2026-10-15:start -->
## 4PDA — дополнительные модельные полевые факты

**Reference only; not hardware-verified.** Данные из пользовательских HTML-архивов; связь `message-N` — только с локальным архивом. Нет новых runtime presets/AT operations. Все кейсы и SHA256: [4PDA field notes](../4PDA-FIELD-NOTES.md).

- **`4PDA-1102595-567`** (danger): В WH3000 Pro внутренний M.2 давал 413c:81d6 вместо ожидаемого 413c:81d7; автор сообщил результат после изоляции RESET pin67. ModemManager-интерфейс ломался после reboot, нативный MBIM /dev/cdc-wdm0 затем поднялся. **MedveModem:** Отличать hardware pin-state и драйверную ошибку; pin insulation — только ручная аппаратная процедура, не универсальная рекомендация. [4PDA topic](https://4pda.to/forum/index.php?showtopic=1102595).
- **`4PDA-PRIMARY-MM-P11`** (read): a router maker's firmware AX3000 with DW5821e registered LTE but did not bring up a usable data bearer. **MedveModem:** Distinguish registered/network-data state. [4PDA topic](https://4pda.to/forum/index.php?showtopic=1080524&st=400).

<!-- 4pda-field-2026-10-15:end -->


<!-- upstream-another modem manager-v3.5.2:start -->
## Field incidents — a field report another modem manager

**External field reports / source comments, not MedveModem bench verification.** Pin `c2bd09cbef546c12b4fdd80d105993eaa3fb569b` (2026-10-15). No recipe below is enabled in runtime profiles.

### t77-usbmode-config-zero

**Observation:** usb-mode.json config:0 removed cdc_mbim/wwan; AT remained; deleting harmful rule with backup alone may not restore already unconfigured device.

- **Scope:** usb_ids=413c:81d7, 413c:81e0, 413c:81e4, 413c:81e6, 413c:81d8; sysfs_config=0
- **Type / confidence:** `composition-hazard` / `external-field-report`
- **Regression contracts:** do not call composition 0 a valid data mode; keep last-known-good bConfigurationValue; only reapply config when data interfaces absent, not on healthy link
- **Safety:** Editing /etc/usb-mode.json alters another package; do not apply automatically in MedveModem.
- **Original source:** issue / release / pinned source

### t77-fastboot-pin67

**Observation:** Huasifei WH3000 Pro M.2 pin 67 grounded can force Dell DW5821e into fastboot every boot; a field report only sends reboot, does not flash.

- **Scope:** bootloader_usb_ids=413c:81d6, 413c:81e1, 1199:9070; non_bootloader_ids=413c:81e4, 413c:81e6; signature=ff/42/03 undriven only when single interface
- **Type / confidence:** `bootloader-rescue` / `external-field-report`
- **Regression contracts:** exclude EDL 05c6:9008; do not classify working 81e4/81e6 as bootloader; limit attempts and avoid concurrent flasher
- **Safety:** fastboot reboot is never a flash; manual opt-in in MedveModem; repeated bootloader entry requires fixing wiring.
- **Original source:** issue / release / pinned source

### hp-lt4120-usbmode-config-zero

**Observation:** HP lt4120 03f0:9d1d had four usbmode config:0 deconfigurations, taking away cdc_ether; module had no CD-ROM mode.

- **Scope:** model=HP lt4120 / T77W595; usb_ids=03f0:9d1d
- **Type / confidence:** `composition-hazard` / `external-field-report`
- **Regression contracts:** working-data-interface must veto config:0; missing data after deconfigure must be diagnosed before reset
- **Safety:** Different model than T77W968; share only failure-mode, not vendor AT dialect.
- **Original source:** issue / release / pinned source

### Composition and boot-mode recipes (reference only)

Exact operation stages, exit checks and prerequisites: [composition matrix](../COMPOSITION-AND-BOOT-MODES.md).

- **`dw5821e-usb-config-restoration`** — `DRIVER_COMPOSITION_REPAIR`; 413c:81d7/81e0 config 0 with no cdc-wdm/wwan → last known good USB bConfigurationValue; explicit approval required; Never treat config=0 as a selectable working mode.
- **`foxconn-fastboot-exit`** — `BOOTLOADER_EXIT_ONLY`; DW5821e true fastboot ff/42/03 or 413c:81d6 / 81e1 → normal USB modem, after one reboot; explicit approval required; 413c:81e4 and 413c:81e6 are WORKING DW5829e compositions, not fastboot.

<!-- upstream-another modem manager-v3.5.2:end -->

# Quectel RM520N / RM5xx Qualcomm 5G family

> **Status:** `reference-rich-with-field-hazards` · external evidence is not runtime verification.

This page groups the popular Qualcomm-based RM500/RM502/RM520/RG520 generation only where the sources show shared command/transport behavior. Regional variants and firmware remain separate evidence.

## Transport model

QModem records the family with a very broad USB transport matrix:

- QMI / GobiNet;
- MBIM;
- ECM;
- RNDIS;
- NCM.

For PCIe variants it records **QMI / GobiNet / MBIM**.

a field report's RM520N-GLAP `17cb:0308` PCIe/MHI profile deliberately reuses the RM520N-GL AT radio profile: the control endpoint becomes `/dev/wwan<N>at<M>`, but the radio command language is the same.

This means Zoo must keep these dimensions separate:

```text
model + firmware
  -> bus (USB / PCIe-MHI)
  -> current composition
  -> data owner/protocol
  -> AT/QMI control endpoint
```

## Radio / cell telemetry

The strongest shared corpus is:

- `QENG="servingcell"` / `QENG="neighbourcell"`;
- `QCAINFO`;
- `QRSRP`;
- `QNWINFO`;
- `QTEMP`;
- `QNWPREFCFG` for 5G-era mode/band preference;
- `QNWLOCK` for cell locking.

QModem's RM520N-GL evidence marks cell lock as **non-persistent across reboot**.

## SMS / SIM / eSIM

QModem records for RM520N-GL firmware `RM520NGLAAR03A03M4G`:

- `AT+CNMI=2,1,0,0,0`;
- SMS URC prefix `+CMTI:`;
- setup must be reapplied after reboot.

It also records voice-related URCs `RING`, `+CLCC:`, and `NO CARRIER`.

a field report's capability map includes RM500Q/RM520N variants with eUICC support; slot control can use `QUIMSLOT` when the firmware exposes it. This must be capability-tested rather than assumed from the Quectel badge.

## Dangerous composition / recovery commands

This family is one of the strongest reasons for keeping destructive knowledge in Zoo.

a field report explicitly marks writes to `QPCIE`, `QCFG=usbcfg`, `QCFG=data_interface`, `QCFG=pcie/mode`, `QFASTBOOT` and `QPRTPARA=3` as dangerous.

Most severe observation: `AT+QPCIE="adb",1` on a PCIe RM520N was reported to disable the USB ports persistently; cited recovery required EDL/reflash.

## Known AT command corpus

| Command | Category | Risk | Purpose | Source |
|---|---|---|---|---|
| `AT+QENG="servingcell"` | cell.telemetry | **READ** | Serving LTE/NR cell, registration and signal detail. | a field report/QModem |
| `AT+QENG="neighbourcell"` | cell.telemetry | **READ** | Neighbour-cell report; response layout varies by generation/firmware. | a field report/QModem |
| `AT+QCAINFO` | radio.ca | **READ** | PCC/SCC aggregation and band/channel information. | a field report/QModem |
| `AT+QRSRP` | radio.signal | **READ** | Per-branch RSRP where supported. | a field report Quectel templates |
| `AT+QNWINFO` | radio.serving | **READ** | Current access technology/operator/band/channel summary. | a field report/QModem |
| `AT+QTEMP` | hardware.temperature | **READ** | Temperature sensor report. | a field report/QModem |
| `AT+QCFG="usbnet"` | transport.composition | **READ** | Read current USB network composition/mode. | a field report/QModem |
| `AT+QCFG="usbnet",<mode>` | transport.composition | **HIGH** | Change USB network mode; may re-enumerate and change visible control/data interfaces. | QModem + a field report hazard policy |
| `AT+QCFG="usbcfg",...` | transport.composition | **HIGH** | Change USB function composition. Wrong values can make the router lose required ports. | a field report DANGEROUS_AT |
| `AT+QCFG="data_interface",...` | transport.composition | **HIGH** | Change data-interface selection between USB/PCIe-related paths. | a field report DANGEROUS_AT |
| `AT+QCFG="pcie/mode",...` | transport.pcie | **HIGH** | Change PCIe operating mode; can move the modem away from the currently usable host path. | a field report DANGEROUS_AT |
| `AT+QPCIE="adb",1` | transport.pcie | **DESTRUCTIVE** | Field-reported on PCIe RM520N to disable all USB ports persistently; cited recovery required EDL/reflash. | a field report field hazard notes |
| `AT+QFASTBOOT` | bootloader | **HIGH** | Enter fastboot/bootloader path; router may lose the modem until recovery/reboot. | a field report DANGEROUS_AT |
| `AT+QPRTPARA=3` | nv.parameters | **DESTRUCTIVE** | Parameter reset operation; retained as hazardous historical knowledge. | a field report DANGEROUS_AT |
| `AT+QNWPREFCFG="mode_pref"` | radio.mode | **READ** | Read RAT preference on 5G Quectel generations. | QModem/a field report |
| `AT+QNWPREFCFG="mode_pref",<mode>` | radio.mode | **MUTATING** | Set RAT preference. | QModem/a field report |
| `AT+QNWPREFCFG="<band-item>"` | radio.band | **READ** | Read LTE/NR band preference item selected by firmware family. | QModem |
| `AT+QNWPREFCFG="<band-item>",<mask>` | radio.band | **MUTATING** | Change LTE/NR band preference mask. | QModem |
| `AT+QNWLOCK="<type>"` | cell.lock | **READ** | Read Quectel cell-lock state for the requested lock type. | QModem/a field report |
| `AT+QNWLOCK="<type>",<args>` | cell.lock | **MUTATING** | Apply cell lock; exact arguments are generation/RAT-specific. | QModem/a field report |
| `AT+QNWLOCK="<type>",0` | cell.lock | **MUTATING** | Clear matching cell lock. | QModem |
| `AT+QUIMSLOT?` | sim.switch | **READ** | Read active SIM slot where firmware implements Quectel slot control. | QModem/a field report |
| `AT+QUIMSLOT=<slot>` | sim.switch | **MUTATING** | Switch SIM slot; capability is model/firmware-dependent. | QModem |
| `AT+QMBNCFG="List"` | carrier.mbn | **READ** | List carrier MBN profiles. | a field report Quectel templates |
| `AT+CNMI=2,1,0,0,0` | sms.urc | **MUTATING** | Enable +CMTI SMS notifications; QModem RM520N-GL evidence says reapply after reboot. | QModem RM520N-GL record |
| `AT+CFUN=1,1` | reset | **MUTATING** | Restart modem; used after some persistent configuration operations. | common Quectel practice / source profiles |


## Source interpretation

- **a field report**: richest current RM520N parser, PCIe/USB hazard knowledge and field comments.
- **QModem**: broad regional model/transport database, SMS URC and vendor wrapper corpus.
- **MedveModem**: keeps those observations separate from verified capabilities.

## MedveModem model

No write should be selected from VID:PID alone. A safe future semantic operation needs model + firmware + bus + current composition + owner + lease.

## Telegram + vendor field evidence

### GLAP is not GLAA

The Telegram export distinguishes `RM520NGLAP-M20-SGASA` from `RM520NGLAA-M20-SGASA`. Quectel support independently confirms the important part: GLAP/eFuse variants are PCIe-only and cannot simply be switched back to USB with an AT command. Exact ordering code must therefore be part of capability identity.

### Firmware can change regional operability

A chat warning about Russian registration restrictions is externally corroborated by a Quectel forum post reproducing the `RM520NGLAAR01A07M4G` release-note statement restricting normal registration in **RUS/IRN** and warning against downgrade. Zoo scopes this to affected firmware; it is not generalized to every RM520N branch.

### QNWLOCK is experimental

Quectel support repeatedly describes `QNWLOCK` as a testing command rather than a commercial control interface and states `common/5g` does not lock NSA cells. This makes post-action attach validation mandatory if a future MedveModem Expert action exposes it.

See [Telegram field notes](../TELEGRAM-FIELD-NOTES.md).

<!-- 4pda-field-2026-10-15:start -->
## Что сообщают о модели на 4PDA

**На стенде не проверено.** Номер `message-N` относится только к локальному HTML-архиву. По этим отчётам мы не добавляли готовых настроек или AT-команд. [Все наблюдения и контрольные суммы SHA256](../4PDA-FIELD-NOTES.md).

- **`4PDA-1106442-2`** (чтение): По данным автора, версия AA поддерживает USB и PCIe, а AP — только PCIe. **MedveModem:** Разделить профили `usb` и `pcie_mhi`. У версии AP не искать отсутствующие USB-интерфейсы. [Тема на 4PDA](https://4pda.to/forum/index.php?showtopic=1106442).
- **`4PDA-1106442-93`** (опасно): После переходов RJ45↔QMI связь не поднималась, хотя роутер распознавал модем. **MedveModem:** Сохранить состояние маршрутов QMAP/MPDN. При переходе на резерв не менять usbnet без диагностики. [Тема на 4PDA](https://4pda.to/forum/index.php?showtopic=1106442).
- **`4PDA-1106442-1938`** (опасно): После прошивки AP инженерного образца на 001 аппарат был недоступен. Автор восстановил EDL/QFIL с erase-all и затем с помощью собственной резервной копии; аналогичный опыт для HP. **MedveModem:** При автоматическом восстановлении запрещены EDL и полное стирание (erase-all). [Тема на 4PDA](https://4pda.to/forum/index.php?showtopic=1106442).
- **`4PDA-1106442-2375`** (опасно): У версии AP после смены режима USB через AT пропал доступ к AT-порту. Другой AA временно оживал после прошивки на ~2 дня, затем снова переставал отвечать. **MedveModem:** Модем может быть доступен и без AT-порта. Различать PCIe, QDL и USB. Не повторять прошивку циклически. [Тема на 4PDA](https://4pda.to/forum/index.php?showtopic=1106442).
- **`4PDA-1106442-2378`** (чтение): В AT+QCAINFO автор получил PCC LTE B3 и SCC B1, B3, B7, B7 — одновременно пять LTE компонент. **MedveModem:** Учитывать переменное число SCC и повторы диапазонов. Разовый замер не даёт полного списка поддерживаемых комбинаций. [Тема на 4PDA](https://4pda.to/forum/index.php?showtopic=1106442).

<!-- 4pda-field-2026-10-15:end -->


## Field incidents

**External field reports / source comments, not MedveModem bench verification.** No recipe below is enabled in runtime profiles.

### Composition and boot-mode recipes (reference only)

Exact operation stages, exit checks and prerequisites: [composition matrix](../COMPOSITION-AND-BOOT-MODES.md).

- **`quectel-usbnet`** — `COMPOSITION_MUTATION`; Quectel USB composition driver-dependent → QMI/MBIM/ECM/RNDIS variant; explicit approval required; Mode number mappings differ by Quectel model; no universal value table.



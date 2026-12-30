# SIMCom SIM7100 / SIM7600 / SIM79xx

[← Modem Zoo](../README.en.md) · [Русский](simcom-sim7x.md) · **English**

> **Status:** `external-reference-unvalidated` · SIMCom, LTE/5G variants.

CPSI parser RAT-specific; USB IDs overlap SIMCom families, AT+CGMM required.

## Identity and owner

- Model aliases: `sim7100`, `sim7600`, `sim7906`, `sim7912`.
- USB/PCI IDs are **candidates**, not physical identity or proof of supported transport.
- Resolve with sysfs topology, USB interface descriptors, driver binding, identity from authorised control owner and firmware.
- Any composition, APDU, reset or bootloader operations are reference-only until validated on a matching physical device.

## SIM82xx (5G): which profile they get

SIM8200, SIM8202, SIM8260 and SIM8262 are 5G modules, not SIM7600. The SIM8200 generation shares `1e0e:9001` with the SIM7600 (the
same USB PID setting), so in that composition MedveModem gives it the profile `simcom-sim7600-9001`; other PIDs fall to the
family profile `simcom` (9002 and 9004 are named for the SIM8200 too, `docs/PROFILES-AUDIT.md`). The model comes from `AT+CGMM` only.

- Read and tested on examples of the SIM82XX_SIM83XX AT manual V1.03.11: `+CPSI` in LTE, NR SA and EN-DC
  (`tests/fixtures/field/1e0e9001/`). `+CNMP` knows 71 (NR only) and 109 (LTE + NR).
- `+CNBP` covers the 2G/3G and LTE masks; the choice of NR bands is not implemented.
- SIM8260 and SIM8262: no observation of ours, their USB IDs included. The shared ID is an expectation, to be confirmed
  by `lsusb` and `AT+CGMM` from a live module.
- No SIM82xx has been on our bench.

## Related reference

- [USB composition and boot mode recipes](../COMPOSITION-AND-BOOT-MODES.en.md)

## Field incidents

**External field reports / source comments, not MedveModem bench verification.** No recipe below is enabled in runtime profiles.

### simcom-cpsi-mixed-format

**Observation:** SIM7100 GSM CPSI layout differs from LTE; RSSI -86 must not be displayed as LTE band B-86.

- **Scope:** models=SIM7100, SIM7600, SIM7906, SIM7912; usb_ids=1e0e:9001, 1e0e:9002, 1e0e:9004
- **Type / confidence:** `telemetry-parser` / `external-field-report`
- **Regression contracts:** parse RAT before choosing CPSI field offsets; never parse a negative RSSI value as a band
- **Safety:** Similar PID does not prove same SIMCom model; AT+CGMM after safe lease.

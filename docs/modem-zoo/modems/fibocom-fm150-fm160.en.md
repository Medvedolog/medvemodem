# Fibocom FM150 / FM160 Qualcomm 5G family

[← Modem Zoo](../README.en.md) · [Русский](fibocom-fm150-fm160.md) · **English**

> **Status:** `reference-only` · deliberately conservative.

FM150/FM160 is separated from FM350 and L850/L860 because it is a **Qualcomm** Fibocom generation.

## Transport evidence

QModem currently records FM160 variants as:

- PCIe: **QMI + MBIM**;
- USB: **QMI + GobiNet + ECM + MBIM + RNDIS + NCM**.

a field report's eSIM capability map associates `2cb7:0104/0105` with FM150/FM160.

## What Zoo does not claim yet

Current source evidence is much thinner for model-specific FM160 AT behavior than for FM350 or L860. Therefore this page intentionally does **not** copy:

- FM350 `GTACT` semantics;
- FM350 USB `GTUSBMODE 40/41` behavior;
- L850/L860 `XACT`;
- L860 `cal_usbmode` NVM recipes.

QModem's generic Fibocom wrapper corpus is still available in [Extended AT reference](../AT-REFERENCE.en.md), but those commands remain **candidates** until tied to an FM150/FM160 firmware or a verified field report.

## Known useful facts

- vendor: Fibocom;
- platform: Qualcomm;
- eUICC-capable IDs are known from a field report's capability map;
- transport support is rich in QModem;
- model-specific command promotion needs more evidence.

This is preferable to manufacturing a “complete” page by mixing three unrelated Fibocom generations.

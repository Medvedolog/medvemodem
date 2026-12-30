# Foxconn T99W373 / Dell DW5932e / Thales MV32-W (Qualcomm Snapdragon X62, SDX62)

[← Modem Zoo](../README.en.md) · [Русский](foxconn-t99w373.md) · **English**

> **Status:** `experimental` · USB profiles `foxconn-t99w373-0489-e0f0`, `thales-mv32w-1e2d-00f1` … `00f4` · no bench of ours; USB `0489:e0f0` seen live at a tester's (2026-12-02). **PCIe/MHI operation is not validated by MedveModem.**
> The owner, 2026-11-06: «добавь экспериментальный, пусть хотя бы инет поднимается».

## Identity

| VID:PID | What it is | Source |
|---|---|---|
| `0489:e0f0` | Foxconn T99W373, USB | another modem manager field notes, our hardware inventory (imported) |
| `1e2d:00f1` | Thales MV32-W-A, MBIM | QModem modem_support.json |
| `1e2d:00f2` | Thales MV32-W-B, MBIM or RMNET | QModem modem_support.json |
| `1e2d:00f3`, `1e2d:00f4` | MV32-W, composition not documented to us | another modem manager field notes |
| PCIe `105b:e0d9` | Foxconn T99W373 (SDX62), MHI | [Linux 6.12, `pci_generic.c`](https://github.com/torvalds/linux/blob/v6.12/drivers/bus/mhi/host/pci_generic.c#L775-L778) |
| PCIe `105b:e0f5` | Dell DW5932e with eSIM (SDX62), MHI | [Linux 6.12, `pci_generic.c`](https://github.com/torvalds/linux/blob/v6.12/drivers/bus/mhi/host/pci_generic.c#L786-L789) |
| PCIe `105b:e0f9` | Dell DW5932e without eSIM (SDX62), MHI | [Linux 6.12, `pci_generic.c`](https://github.com/torvalds/linux/blob/v6.12/drivers/bus/mhi/host/pci_generic.c#L789-L791) |

The formerly listed PCIe IDs `105b:e118`, `105b:e11d` and `105b:e11e` belong to **SDX72** (T99W515 / DW5934e), **not** to the T99W373 / DW5932e SDX62 family; see the [Linux MHI PCI table](https://github.com/torvalds/linux/blob/v6.12/drivers/bus/mhi/host/pci_generic.c#L792-L800) (the owner, public repository, 2026-12-02).

another modem manager's notes also put T99W373 under `05c6:90d5` with ModemManager (a label only): there the T99W175's
MBIM profile takes it.

**Dell documentation:** The Latitude 7350 lists DW5932e as an **M.2 3042 Key-B, PCIe Gen3** module with **5G NR n79** support ([Dell WWAN specifications](https://www.dell.com/support/manuals/en-sg/latitude-13-7350-2-in-1-laptop/lati_7350_om/wwan-module?guid=guid-125f5281-9e65-4d5b-a699-0d47ce212c0c&lang=en-us)). Do not assume a DW5932e board exposes usable USB WWAN just because the USB profile exists.

## What MedveModem does

- **PCIe/MHI case:** Linux 6.12 has MHI PCI ID entries for the SDX62 modules above, but this proves only that the
  kernel has matching entries. PCIe/MHI driver availability, userspace integration, SIM, data session and internet
  connectivity must all be tested on the actual OpenWrt build. The USB profile does not cover this PCIe path.

- The internet through ModemManager over MBIM: `cdc_mbim` binds an MBIM function by its USB class, so no ID table is
  needed for the data path. An RMNET composition needs `qmi_wwan` to know the ID; the kernel's table may not, and the
  profile does not bind it (a generic profile by driver applies if it binds anyway).
- The radio over AT, the T99W175's dialect (`foxconn-sdx`): a live `0489:e0f0` (a tester, 2026-12-02, `lsusb`:
  «Foxconn / Hon Hai OLYMPIC USB WWAN Adapter», firmware `FDE.F0.3.0.1.1.VF.001`) answers `AT^SLMODE?`/`AT+SLMODE?`
  and `AT^BAND_PREF?`/`AT+BAND_PREF?` alike (see `foxconn-t99w175.md`, «T99W373 live»); the reading is a test now.
  Writes are not seen live yet.
- `0489:e0f0`: the Foxconn FCC unlock hook (`foxconn-qmi`) is offered for the operator to turn on when ModemManager
  keeps the radio off; never by itself.
- Recovery on the operator's request only: reconnect, radio off/on, a reset through ModemManager; 60 s to settle.

## Field notes

- Kilm (4PDA 1125602, 05.11.26): in Russian networks better than the T99W640 and the T99W175.

## For a bench profile

- **PCIe/MHI (preferred for DW5932e):** `lspci -nn`, `dmesg`, `ls /sys/bus/mhi/devices`, `ip -br link`, `mmcli -m any`, kernel version and installed WWAN/MHI modules. Verify modem registration and real data connectivity, not just PCI enumeration.
- **USB:** `lsusb -t`, `cat /sys/kernel/debug/usb/devices` (the modem's block), `mmcli -m any`, the modem's report from its page.

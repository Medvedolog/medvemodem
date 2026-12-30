# 🐻 Modem Zoo

[Русский](README.md) · **English** · [Documentation](../README.md)

Look up a modem by model or USB ID to find connection modes, port assignments, firmware differences and known failure modes. Check the hardware revision and firmware before applying any observation to your device.

**[Browse the catalogue](CATALOG.en.md).** The source data contains 226 hardware IDs, 45 historical USB configuration observations and 131 QModem model records. A listing alone does not establish verified MedveModem support.

## Reference guides

- [Antenna connectors and labels](ANTENNA-CONNECTORS.en.md)
- [USB configurations, mode switching, fastboot and EDL](COMPOSITION-AND-BOOT-MODES.en.md)
- [AT commands by model and the risks of using them](AT-COMMANDS.en.md)
- [AT command templates from QModem and other projects](AT-REFERENCE.en.md)
- [Voice calls](VOICE.en.md)
- [Telegram field notes](TELEGRAM-FIELD-NOTES.en.md) — 1,090 technical entries indexed from 34,739 messages.
- [4PDA field reports](4PDA-FIELD-NOTES.en.md) — 119 observations and 44 regression scenarios. The original reports include Russian text.

## Models and families

- [Fibocom FM350 / RW350](modems/fibocom-fm350.en.md)
- [Foxconn T99W175](modems/foxconn-t99w175.en.md)
- [Quectel RM520N / RM5xx Qualcomm 5G](modems/quectel-rm520n.en.md)
- [Foxconn T77W968 / Dell DW5821e](modems/foxconn-t77w968.en.md)
- [Quectel EC25 / EG25 / EP06 / EM12 LTE](modems/quectel-lte-ec25-ep06-em12.en.md)
- [Fibocom L850 / L860 Intel XMM](modems/fibocom-l850-l860.en.md)
- [Fibocom FM150 / FM160 Qualcomm 5G](modems/fibocom-fm150-fm160.en.md)
- [Quectel RM551E-GL — USB and PCIe, live band changes and AT port contention](modems/quectel-rm551e.en.md)
- [Quectel RM530N-GL — Release 16, Sub-6 and mmWave, USB and PCIe](modems/quectel-rm530n.en.md)
- [Fibocom FM190W-GL — SDX75, USB and PCIe](modems/fibocom-fm190w.en.md)
- [Fibocom FM650-CN — UNISOC V510 and V516 revisions](modems/fibocom-fm650.en.md)
- [Compal RXM-G1 / SG500M2-X / VOS5G](modems/compal-rxm-g1.en.md)
- [Sierra EM9190 / EM9191 / EM9291](modems/sierra-em919x.en.md)
- [SIMCom SIM7100 / SIM7600 / SIM79xx](modems/simcom-sim7x.en.md)
- [ZTE MF79 / MF286 / Tenda MF6 / OLAX](modems/zte-mf-family.en.md)
- [Huawei E3372 / HiLink](modems/huawei-hilink.en.md)
- [MikroTik R11e-LTE](modems/mikrotik-r11e.en.md)
- [Telit LM960 / LN960 / FN990](modems/telit-lm-fn.en.md)
- [iPhone USB tethering](modems/iphone-tether.en.md)
- [TD Tech MT5700M-CN — NCM, Huawei-style AT commands, no profile yet](modems/tdtech-mt5700.en.md)
- [Foxconn T99W373](modems/foxconn-t99w373.en.md)
- [Foxconn T99W640](modems/foxconn-t99w640.en.md)
- [Foxconn T99W640 — AT commands and diagnostics](modems/foxconn-t99w640-at-diag.en.md)
- [MegaFon MF150-4](modems/megafon-mf150-4.en.md)
- [MSM8916 devices running OpenWrt](modems/msm8916-openwrt-stick.en.md)
- [UZ801 and UFI](modems/uz801-ufi.en.md)

## Confidence labels

- **verified** — tested by the project on specific hardware and firmware.
- **multi-source** — independent sources agree.
- **reference** — external information awaiting our own tests.
- **hazard** — a risk of losing control, conflicting identifiers or irreversible changes.
- **experimental** — incomplete syntax or indirect confirmation.
- **contradictory** — sources disagree. Both accounts are retained.

## Sources

Community projects and field reports document ports and USB configurations. We use QModem to compare model records, port rules, vendor commands, AT access and SMS handling. Quectel and Fibocom documentation helps distinguish generations, radio capabilities and physical interfaces. Check the actual interfaces in OpenWrt separately.

The Telegram reports from 2023–2026 and the 4PDA archive dated 15 October 2026 cover diagnostics, failures and recovery. The original chat exports are not published. **The examples do not trigger automatic commands.** The English edition preserves original technical notes, including Russian reports and quotations where applicable.

### Updating the reference

The source project keeps hardware data in `profiles/catalog/`, evidence in `reference/evidence/`, cross-references in `docs/catalog-provenance.json` and family groupings and notes in `reference/modem-zoo/`.

After updating the source data, run `python3 tools/build_modem_zoo.py`. The `--check` option and `tests/test_modem_zoo.py` detect discrepancies between source data and generated pages.

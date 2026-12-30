# Telit LM960 / LN960 / FN990

[← Modem Zoo](../README.en.md) · [Русский](telit-lm-fn.md) · **English**

> **Status:** `external-reference-unvalidated` · Telit, Qualcomm 4G/5G.

CA/status via Telit AT dialect; USSD may require disruptive RAT switch.

## Identity and owner

- Model aliases: `lm960`, `ln960`, `fn990`.
- USB/PCI IDs are **candidates**, not physical identity or proof of supported transport.
- Resolve with sysfs topology, USB interface descriptors, driver binding, identity from authorised control owner and firmware.
- Any composition, APDU, reset or bootloader operations are reference-only until validated on a matching physical device.

## Related reference

- [USB composition and boot mode recipes](../COMPOSITION-AND-BOOT-MODES.en.md)

## Field incidents

**External field reports / source comments, not MedveModem bench verification.** No recipe below is enabled in runtime profiles.

### telit-lm960-metrics

**Observation:** For LM960 QMI channel owned by dialer, signal/CA may come from AT (#CAINFOEXT/#BND); USSD may require switching to 3G, disrupting service.

- **Scope:** models=LM960, FN990, LN960
- **Type / confidence:** `at-owner` / `external-field-report`
- **Regression contracts:** only use AT telemetry through the control owner; USSD must not cause implicit RAT switch
- **Safety:** Telit LN960 personality does not prove Foxconn T77 vendor dialect.

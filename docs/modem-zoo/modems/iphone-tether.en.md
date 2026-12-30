# iPhone USB tethering

[← Modem Zoo](../README.en.md) · [Русский](iphone-tether.md) · **English**

> **Status:** `external-reference-unvalidated` · Apple, USB hotspot.

Host-managed usbmuxd/trust/DHCP; never use AT modem control or recovery.

## Identity and owner

- Model aliases: `iphone usb tether`.
- USB/PCI IDs are **candidates**, not physical identity or proof of supported transport.
- Resolve with sysfs topology, USB interface descriptors, driver binding, identity from authorised control owner and firmware.
- Any composition, APDU, reset or bootloader operations are reference-only until validated on a matching physical device.

## Related reference

- [USB composition and boot mode recipes](../COMPOSITION-AND-BOOT-MODES.en.md)

## Field incidents

**External field reports / source comments, not MedveModem bench verification.** No recipe below is enabled in runtime profiles.

### iphone-usb-tether

**Observation:** iPhone USB tether mode uses usbmuxd, trust authorization and hotspot DHCP; not a cellular AT modem.

- **Scope:** models=iPhone USB tether
- **Type / confidence:** `host-network` / `external-field-report`
- **Regression contracts:** no AT, SIM, CFUN or modem USB reset on iPhone tether; trust flow is a user action
- **Safety:** Do not classify missing modem tty as hardware error.

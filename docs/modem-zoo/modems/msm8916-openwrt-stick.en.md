# MSM8916 4G stick running OpenWrt (HMUF02-V05, UFI003 and the like) over a USB gadget

[← Modem Zoo](../README.en.md) · [Русский](msm8916-openwrt-stick.md) · **English**

Source: public issue #23 (2026-12-14) with the router's diagnostic report (OpenWrt 25.12.6 on mediatek/filogic,
MedveModem r50) and the stick's firmware named in it (an msm8916-openwrt build). Field report from a real device.

## What the router sees

- USB `1d6b:0104`, manufacturer «Linux», product «USB Gadget»: the stick's own Linux exposes a configfs gadget.
- NCM only in the mode reported (`cdc_ncm` on interfaces 02/03, a CDC ACM pair 00/01 without a driver): `usb0`, no
  AT port, no QMI/MBIM, no ModemManager. The stick's firmware also offers ECM (`cdc_ether`) and RNDIS instead.
- The stick routes and NATs itself and serves DHCP; its modem, APN and SIM are set in its own LuCI at the gateway.

## How we treat it (r57)

- Profile `usb-gadget-router` (vendor 1d6b) and `usb-gadget-router-0525` (0525, the g_ether gadget): router mode
  only, owner `hilink`, a `proto dhcp` interface on its network device.
- `roles.c`: `cdc_ncm` counts as a router's data path only under such a profile (NCM is a modem's data path as often);
  before r57 the stick was `generic-ncm` and got no interface («no-session», «no supported session path»).
- Tests: `test_discovery.test_an_openwrt_stick_over_a_usb_gadget_is_a_router`,
  `test_daemon.test_an_openwrt_stick_over_ncm_gets_a_dhcp_interface`.

## Colleagues

- another modem manager takes an OpenWrt router on USB as an uplink by the same vendor IDs (0525, 1d6b) and reads
  the neighbour's telemetry from its CGI (`the working notes`, «Gadget-роутер по USB»). Not done
  here: the stick's signal stays in its own LuCI.
- The same MSM8916 stick on its stock firmware in USB modem mode is a different device (05c6:90b4, AT$QCNSP), and
  OpenWrt on the stick itself sees the modem over remoteproc (same delta file).

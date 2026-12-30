# Модемы 4G на MSM8916 с OpenWrt и USB Gadget (HMUF02-V05, UFI003 и аналогичные)

[← Модемный зоопарк](../README.md) · **Русский** · [English](msm8916-openwrt-stick.en.md)

Источник — публичное обращение №23 от 14.12.2026 с диагностикой роутера (OpenWrt 25.12.6, mediatek/filogic, MedveModem r50) и указанием прошивки модема msm8916-openwrt. Данные с реального устройства.

## Что видит роутер

- USB `1d6b:0104`, производитель Linux, устройство USB Gadget. Встроенный Linux создаёт его через configfs.
- В отчёте только NCM (`cdc_ncm` на интерфейсах 02/03, пара CDC ACM 00/01 без драйвера). Есть `usb0`, нет AT-порта, QMI/MBIM и ModemManager. Прошивка также предлагает ECM (`cdc_ether`) и RNDIS.
- Модем самостоятельно выполняет маршрутизацию и NAT, раздаёт адреса по DHCP. Модем, APN и SIM настраивают в его собственной LuCI по адресу шлюза.

## Поддержка с r57

- Профили `usb-gadget-router` (производитель 1d6b) и `usb-gadget-router-0525` (0525, g_ether) работают только в режиме роутера. Управляет `hilink`, на сетевом устройстве создаётся интерфейс `proto dhcp`.
- В `roles.c` драйвер `cdc_ncm` считается каналом данных роутера только для таких профилей. NCM бывает и у обычных модемов. До r57 выбирался `generic-ncm`, интерфейс не создавался («no-session», «no supported session path»).
- Тесты — `test_discovery.test_an_openwrt_stick_over_a_usb_gadget_is_a_router`,
  `test_daemon.test_an_openwrt_stick_over_ncm_gets_a_dhcp_interface`.

## Другие проекты

- В другом менеджере роутер OpenWrt на USB распознаётся по тем же ID производителя (0525, 1d6b). Телеметрия читается через его CGI (`the working notes`, «Gadget-роутер по USB»). В MedveModem такой функции нет. Сигнал виден в LuCI самого модема.
- На штатной прошивке в режиме USB-модема тот же MSM8916 определяется иначе (05c6:90b4, AT$QCNSP). Внутри устройства OpenWrt видит модем через remoteproc (тот же файл различий).

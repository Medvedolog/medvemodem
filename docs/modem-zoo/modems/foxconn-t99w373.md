# Foxconn T99W373 / Dell DW5932e / Thales MV32-W (Qualcomm Snapdragon X62, SDX62)

[← Модемный зоопарк](../README.md) · **Русский** · [English](foxconn-t99w373.en.md)

> **Статус:** `experimental` · профили USB `foxconn-t99w373-0489-e0f0`, `thales-mv32w-1e2d-00f1` … `00f4`. На нашем стенде не проверено. Испытатель подключил `0489:e0f0` 02.12.2026. **Работа по PCIe/MHI в MedveModem не подтверждена.**
> Владелец, 06.11.2026 — «добавь экспериментальный, пусть хотя бы инет поднимается».

## Идентификация

| VID:PID | Устройство | Источник |
|---|---|---|
| `0489:e0f0` | Foxconn T99W373, USB | Наблюдения из другого менеджера, импортированный список оборудования |
| `1e2d:00f1` | Thales MV32-W-A, MBIM | QModem modem_support.json |
| `1e2d:00f2` | Thales MV32-W-B, MBIM или RMNET | QModem modem_support.json |
| `1e2d:00f3`, `1e2d:00f4` | MV32-W, описание интерфейсов отсутствует | Заметки из другого менеджера |
| PCIe `105b:e0d9` | Foxconn T99W373 (SDX62), MHI | [Linux 6.12, `pci_generic.c`](https://github.com/torvalds/linux/blob/v6.12/drivers/bus/mhi/host/pci_generic.c#L775-L778) |
| PCIe `105b:e0f5` | Dell DW5932e с eSIM (SDX62), MHI | [Linux 6.12, `pci_generic.c`](https://github.com/torvalds/linux/blob/v6.12/drivers/bus/mhi/host/pci_generic.c#L786-L789) |
| PCIe `105b:e0f9` | Dell DW5932e без eSIM (SDX62), MHI | [Linux 6.12, `pci_generic.c`](https://github.com/torvalds/linux/blob/v6.12/drivers/bus/mhi/host/pci_generic.c#L789-L791) |

Ранее указанные PCIe ID `105b:e118`, `105b:e11d` и `105b:e11e` принадлежат **SDX72** (T99W515 / DW5934e), а не семейству T99W373 / DW5932e на SDX62. См. [таблицу Linux MHI PCI](https://github.com/torvalds/linux/blob/v6.12/drivers/bus/mhi/host/pci_generic.c#L792-L800), проверено владельцем 02.12.2026.

В заметках другого менеджера T99W373 также подписан как `05c6:90d5` с ModemManager. Для этого ID там выбирается профиль MBIM от T99W175.

**Документация Dell.** В [спецификации Latitude 7350](https://www.dell.com/support/manuals/en-sg/latitude-13-7350-2-in-1-laptop/lati_7350_om/wwan-module?guid=guid-125f5281-9e65-4d5b-a699-0d47ce212c0c&lang=en-us) DW5932e указан как **M.2 3042 Key-B, PCIe Gen3** с **5G NR n79**. Наличие USB-профиля ещё не означает, что плата выводит USB WWAN.

## Как работает MedveModem

- **Подключение по PCIe/MHI:** В Linux 6.12 есть записи MHI PCI для этих SDX62. На конкретной сборке OpenWrt нужно проверить драйверы PCIe/MHI, пользовательские программы, SIM, подключение и доступ в интернет. USB-профиль не охватывает PCIe.

- Для доступа через ModemManager и MBIM драйвер `cdc_mbim` выбирает функцию по классу USB без таблицы ID. Для RMNET нужен ID в `qmi_wwan`. В ядре он может отсутствовать. Профиль не привязывает драйвер самостоятельно. При успешной привязке действует общий профиль драйвера.
- Радиоуправление использует команды T99W175 (`foxconn-sdx`). Модем `0489:e0f0` у испытателя 02.12.2026 (`lsusb` — Foxconn / Hon Hai OLYMPIC USB WWAN Adapter, прошивка `FDE.F0.3.0.1.1.VF.001`) одинаково отвечал на `AT^SLMODE?`/`AT+SLMODE?` и `AT^BAND_PREF?`/`AT+BAND_PREF?`. См. `foxconn-t99w175.md`, раздел о T99W373. На чтение есть тест, запись на устройстве не проверена.
- Для `0489:e0f0` при выключенном радио в ModemManager оператор может сам включить обработчик FCC Foxconn (`foxconn-qmi`). Автозапуска нет.
- Восстановление только по запросу оператора — переподключение, выключение и включение радио, сброс через ModemManager. На стабилизацию отводится 60 с.

## Наблюдения пользователей

- По оценке Kilm (4PDA 1125602, 05.11.2026), в российских сетях работает лучше T99W640 и T99W175.

## Что собрать для проверки на стенде

- **PCIe/MHI (предпочтительно для DW5932e):** `lspci -nn`, `dmesg`, `ls /sys/bus/mhi/devices`, `ip -br link`, `mmcli -m any`, версия ядра и установленные модули WWAN/MHI. Помимо обнаружения PCI проверьте регистрацию модема и реальную передачу данных.
- **USB:** `lsusb -t`, `cat /sys/kernel/debug/usb/devices` (блок модема), `mmcli -m any` и отчёт со страницы модема.

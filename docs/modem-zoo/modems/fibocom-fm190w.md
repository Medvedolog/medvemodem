# Fibocom FM190W-GL

[← Модемный зоопарк](../README.md) · **Русский** · [English](fibocom-fm190w.en.md)

**Статус** — сведения из нескольких источников (`multi-source-reference`). Поддержку в MedveModem пока не проверяли.

FM190W-GL относится к отдельному поколению модемов Fibocom на Snapdragon X75 / SDX75. Его нельзя смешивать ни с FM150/FM160 только потому, что там тоже Qualcomm, ни тем более с MediaTek FM350.

## Поколение модема

По документации Fibocom, FM190W-GL поддерживает 5G SA/NSA, Sub-6 и mmWave, имеет интерфейсы USB и PCIe и построен на Snapdragon X75. При выборе команд важно учитывать поколение.

## Варианты подключения по данным QModem

| Модель | Шина | Режимы | Статус |
|---|---|---|---|
| fm190w-gl | USB | QMI, GobiNet, ECM, MBIM, RNDIS, NCM | reference-unvalidated |
| fm190w-gl | PCIe | QMI | reference-unvalidated |

QMI по PCIe указан в QModem. На стенде MedveModem его не проверяли. Наличие PCIe в спецификации само по себе не определяет, какая программа управляет модемом.

## Что нельзя переносить с других моделей

- **FM350:** Команды GTACT и GTUSBMODE описаны для MediaTek. Переносить их автоматически нельзя.
- **FM150/FM160:** Для команд Qualcomm от других Fibocom нужны отдельные данные по FM190W.
- **Постоянные роли tty:** Не установлены.
- **Особенности из Telegram:** В подборке от 01.10.2026 для FM190W подтверждённых особенностей нет.

В карточку включены только сведения, относящиеся к этому поколению.

## Источники

- Официальная документация Fibocom FM190W-GL, просмотрена 01.10.2026. Snapdragon X75/SDX75, SA/NSA, Sub-6/mmWave, USB/PCIe.
- Версия QModem `c49654efc870f53712ee8e25bf181722eb1466d9`
  - `modem_support.usb.fm190w-gl`
  - `modem_support.pcie.fm190w-gl`
- Запись в базе — `reference/evidence/vendor-family-observations.json`

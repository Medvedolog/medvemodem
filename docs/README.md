# MedveModem Documentation / Документация

**[Зависимости всех пакетов (APK / OPKG) / All package dependencies](DEPENDENCIES.md)** — MedveModem, LuCI, Telegram-бот, lpac, QModem, драйверы ядра и условные зависимости.



[Repository / Репозиторий](../README.md) · [Модемный зоопарк](modem-zoo/README.md) · [Modem Zoo](modem-zoo/README.en.md)

Документация разделена по назначению. **Технические идентификаторы, API, примеры команд, имена файлов и JSON-поля не переводятся.** В зоопарке можно переключаться между русской и английской версиями. В английской версии сохранены исходные сообщения пользователей на русском языке.

| Раздел / Topic | Русский | English |
|---|---|---|
| Установка / Installation | [INSTALL.md](INSTALL.md) | [INSTALL.en.md](INSTALL.en.md) |
| Настройка при белых списках оператора / Operator whitelist setup | [WHITELISTS-RU.md](WHITELISTS-RU.md) | [Русское руководство](WHITELISTS-RU.md) |
| Сборка / Building | [BUILDING.md](BUILDING.md) | [BUILDING.en.md](BUILDING.en.md) |
| Краткое руководство / User guide | [USER-GUIDE.md](USER-GUIDE.md) | [USER-GUIDE.en.md](USER-GUIDE.en.md) |
| Полное руководство / Manual | [MANUAL.md](MANUAL.md) | [MANUAL.en.md](MANUAL.en.md) |
| Кто и когда трогает модем / Modem ownership | [MODEM-OWNERSHIP.md](MODEM-OWNERSHIP.md) | — |
| Консольный экран / Console TUI | [CONSOLE.md](CONSOLE.md) | — |
| ubus API | [Подробный русский справочник](UBUS-API.ru.md) | [Full API reference](UBUS-API.md) |
| Приложение на телефоне | [Интеграция по шагам](APP-INTEGRATION.md), [доступ без root](APP-ACCESS.md) | — |
| Архитектура плагинов / Plugin architecture | [PLUGIN-ARCHITECTURE.ru.md](PLUGIN-ARCHITECTURE.ru.md) | [PLUGIN-ARCHITECTURE.md](PLUGIN-ARCHITECTURE.md) |
| Техническое ТЗ: SIM-слоты и eSIM / SIM-slot and eSIM handoff | [HANDOFF-SIM-SLOTS-ESIM.md](HANDOFF-SIM-SLOTS-ESIM.md) | [Технические идентификаторы сохранены](HANDOFF-SIM-SLOTS-ESIM.md) |
| Темы LuCI / LuCI themes | [LUCI-THEMES.ru.md](LUCI-THEMES.ru.md) | [LUCI-THEMES.md](LUCI-THEMES.md) |
| История / Changelog | [CHANGELOG.md](CHANGELOG.md) | [CHANGELOG.en.md](CHANGELOG.en.md) |
| Хроника развития / Project chronicle | [CHRONICLE.md](CHRONICLE.md) | [In Russian](CHRONICLE.md) |
| Telegram-бот / Telegram bot | [README](../packages/medvemodem-bot/README.md) · [Архитектура и макеты экранов](BOT-ARCHITECTURE.md) | [README.en.md](../packages/medvemodem-bot/README.en.md) · [Architecture and Telegram screen wireframes (RU)](BOT-ARCHITECTURE.md) |
| Поддерживаемые модемы / Supported modems | [SUPPORTED-MODEMS.md](SUPPORTED-MODEMS.md) | [SUPPORTED-MODEMS.md](SUPPORTED-MODEMS.md) (in Russian: the tables are USB IDs and model names) |
| Modem Zoo / Зоопарк модемов | [modem-zoo/README.md](modem-zoo/README.md) | [Modem Zoo](modem-zoo/README.en.md) |

## eSIM — возможности Alpha 1 / Alpha 1 capabilities

**Русский:** MedveModem уже **обнаруживает eSIM** («Диагностика» → «Проверить eSIM»), **читает EID и установленные профили** и **переключает существующие профили** во вкладке «eSIM». **До Alpha 2** новые профили на встроенную eUICC или UICC/9eSIM загружайте через совместимый телефон с приложением карты либо EasyEUICC/OpenEUICC на Android. Загрузка и удаление из MedveModem пока недоступны. Подробнее — в [полном руководстве](MANUAL.md#531-esim).

**English:** Alpha 1 can **detect eSIM** (Diagnostics → Check for an eSIM), **read EID and installed profiles**, and **switch between already stored profiles** in the eSIM tab. **Until Alpha 2**, provision new profiles on an embedded eUICC or removable UICC/9eSIM through a compatible phone and card app or EasyEUICC/OpenEUICC on Android. In-app profile downloads and deletion are not yet available. See the [manual](MANUAL.en.md#531-esim).

## Состояние перевода / Translation coverage

- **Full translated counterparts:** installation, building, quick user guide, full manual (11 chapters), Telegram bot guide, plugin architecture, LuCI theme guidelines and the release history.
- **ubus API:** подробный русский справочник методов и полей с сохранением идентификаторов; английский оригинал остаётся исходным контрактом для сверки.
- **Changelog:** английский журнал ведётся с каждой версией, как и русский; старые описания местами сокращены.
- **Modem Zoo:** [English index](modem-zoo/README.en.md) and [Russian index](modem-zoo/README.md). Original field reports may contain Russian text.
- **Telegram bot:** English translation is now available alongside the original Russian/mixed document.

Translations describe the corresponding source documents but **do not replace code-level verification**. The English ubus API reference is the canonical method/field catalog. For the current package build status, consult [Actions](https://github.com/Medvedolog/medvemodem/actions) and [Releases](https://github.com/Medvedolog/medvemodem/releases).

## For contributors / Для участников

Report discrepancies through [GitHub Issues](https://github.com/Medvedolog/medvemodem/issues). Include the exact firmware release, modem model, MedveModem version and a redacted diagnostic report. Do not publish IMEI, ICCID, IMSI, credentials or unredacted SMS messages.

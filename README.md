<div align="center">

# 🐻 MedveModem

**Медвемодемный менеджер для OpenWrt. Следит за связью, переключает каналы и возвращает модемы в сеть.**

[![Build](https://github.com/Medvedolog/medvemodem/actions/workflows/build.yml/badge.svg)](https://github.com/Medvedolog/medvemodem/actions/workflows/build.yml)
[![License: GPLv3](https://img.shields.io/badge/license-GPL--3.0--only-blue.svg)](LICENSE)
![Status: Alpha](https://img.shields.io/badge/status-alpha-orange.svg)
![OpenWrt](https://img.shields.io/badge/OpenWrt-24.10%20%7C%2025.12-00B5E2.svg)

**[▶ Попробовать демо](https://medvedolog.github.io/medvemodem/) · [Установить](#установка) · [Мой модем подойдёт?](#подойдёт-ли-мой-модем) · [Что-то не работает](#если-что-то-не-работает) · [🇬🇧 English](#in-english)**

[Выпуски](https://github.com/Medvedolog/medvemodem/releases) · [Changelog](docs/CHANGELOG.md) · [Модемный зоопарк](docs/modem-zoo/README.md) · [Скриншоты](screenshots/README.md) · [Новости в Telegram](https://t.me/medvenews)

[![Главная страница MedveModem: карточки модемов, резервные каналы и состояние связи](screenshots/01-modems-cards.png)](screenshots/README.md)

</div>

## Что это

Модем в роутере часто ведёт себя так: в LuCI написано «подключено», а интернета нет; после перезагрузки модем получил чужие настройки;
SMS с кодом можно прочитать только через консоль. MedveModem берёт это на себя.

- **Подключает.** Узнаёт модем, создаёт интерфейс, подбирает APN по SIM-карте.
- **Следит за интернетом.** Проверяет, что интернет через модем действительно есть, а не верит надписи «подключено».
- **Чинит связь.** Действует по шагам, от мягких к жёстким, и применяет только те, что безопасны для этой модели.
- **Переключает на резерв.** Модемы, кабель провайдера и Wi-Fi работают как основной и запасные каналы. Когда основной оживает, интернет возвращается на него.
- **Показывает всё в одном месте.** Сигнал, SMS, USSD, трафик по SIM-картам, температура — в LuCI, в Telegram-боте и в консоли.

Удалять ModemManager не нужно: MedveModem работает поверх ModemManager, QModem и штатных средств OpenWrt и следит, чтобы они
не мешали друг другу. [Как это устроено](#как-устроено).

> [!WARNING]
> **Это альфа-версия.** Сохраните другой способ попасть на роутер: кабель, Wi-Fi или последовательную консоль. При обновлении связь через модем может прерваться.

## Подойдёт ли мой модем

**Проверены на живых роутерах:**

| Модем | Что работает |
|---|---|
| Foxconn T99W175 (Snapdragon X55) | подключение, 5G, SMS, USSD (на время запроса уходит в 3G) |
| Dell DW5821e (T77W968) | подключение, SMS, USSD |
| Fibocom FM350-GL | подключение, 5G, SMS; USSD не поддерживает прошивка модема |
| Quectel EP06 | подключение, сигнал; USSD не подтверждён |
| Huawei E3372 (HiLink) | подключение, SMS, USSD |
| МегаФон M150-4 / MF150-4 | сигнал, SMS, USSD |
| UZ801 (UFI-модем) | сигнал, учёт трафика |
| Huawei E171, ZTE MF100 | подключение; у E171 также SMS |
| Телефоны Android и iPhone по USB | подключение |

Ещё около сотни моделей Quectel, Sierra, SIMCom, Telit, Huawei, ZTE и других **распознаются, но на живом роутере не проверялись**. Рискованные действия для
них отключены. [Полный список с USB ID](docs/SUPPORTED-MODEMS.md).

**Роутер** — OpenWrt **24.10** или **25.12** на одной из платформ:

| Платформа | Примеры роутеров |
|---|---|
| `aarch64_cortex-a53` | MediaTek Filogic (GL-MT6000 и другие), Orange Pi Zero 3, Nokia XG-040G-MD |
| `aarch64_generic` | Rockchip (NanoPi R3S и другие), Raspberry Pi с 64-битной системой |
| `x86_64` | мини-ПК, виртуальные машины |
| `mipsel_24kc` | MT7621 (Xiaomi R3G и похожие). На 128 МБ памяти вместе с ModemManager и ботом тесно |

Свою платформу покажет команда `. /etc/openwrt_release; echo $DISTRIB_ARCH`.

## Установка

Подключитесь к роутеру по SSH под `root` и выполните:

```sh
wget -O /tmp/medvemodem-install.sh https://raw.githubusercontent.com/Medvedolog/medvemodem/main/medvemodem-install.sh && sh /tmp/medvemodem-install.sh
```

Установщик сам выберет свежий выпуск под ваш роутер, проверит контрольные суммы и предупредит, если на роутере есть другой менеджер модемов.
Telegram-бот предлагается отдельно.

**Дальше:**

1. Откройте в LuCI «Модем» → «MedveModem».
2. Модем появится сам. Если интернета через него ещё нет, нажмите «Подключить».
3. Если модемов несколько, выберите основной кнопкой «Сделать основным». Остальные станут резервом.

Обновление — там же, в «Настройках»: проверка и установка только по вашей команде. Установка из архива, обновление, удаление и состав пакетов —
в [инструкции](docs/INSTALL.md).

## Что умеет

<details>
<summary><b>Подключение и восстановление</b></summary>

- Настройки закреплены за самим модемом, а не за портом USB: переставили модем — они переехали вместе с ним.
- Недостающие драйверы и программы ставятся кнопкой из LuCI.
- [Шаги восстановления](screenshots/04-diagnostics-recovery.png): переподключение, поиск сети, перезагрузка модема, перезапуск драйвера, сброс USB и питания порта. С паузами и лимитами, чтобы не мучить модем зря.
- Если роутер испробовал всё, бот напишет, какой модем не ожил, что уже сделано и что сделать вам.
- «Заморозка»: модем не трогает никто — ни MedveModem, ни ModemManager, ни QModem.
- TTL 64, выбор слота SIM, смена режима USB у моделей, которые это умеют.

</details>

<details>
<summary><b>Несколько каналов</b></summary>

- [Порядок каналов](screenshots/08-uplink-matrix.png) и переключение без перезагрузки сети.
- [Проверка сайтов и скорости](screenshots/12-site-access-speed-check.png) через выбранный канал.
- Лимиты трафика по SIM-картам: предупреждение и перевод канала в резерв.
- Канал «только вручную»: сам он основным не станет.

</details>

<details>
<summary><b>Сигнал, SMS и eSIM</b></summary>

- [Сигнал по несущим и антеннам](screenshots/03-network-signal.png), [агрегация частот](screenshots/05-carrier-aggregation.png), соседние соты, температура модема.
- Выбор сети и диапазонов. Если связь после этого пропала, прежние настройки вернутся сами.
- SMS в виде переписки, контакты, пересылка в Telegram, ntfy или на свой адрес, архив на роутере.
- USSD: баланс и команды оператора.
- eSIM: чтение чипа и переключение между уже записанными профилями.

</details>

<details>
<summary><b>Белые списки оператора</b></summary>

- [Распознаёт](screenshots/09-whitelists.png), что оператор открывает только разрешённые сайты, и не перезагружает модем зря.
- Умеет включать туннель podkop 0.8+ или forkop 2.0 на время ограничений. [Как настроить](docs/WHITELISTS-RU.md).

</details>

<details>
<summary><b>Telegram-бот</b></summary>

- Оповещения об обрывах и восстановлении, сводка за сутки, SMS, отчёт файлом.
- Управление модемами из чата, если вы его разрешите.
- Если Telegram заблокирован, бот ищет другой путь: прокси или любой доступный канал. [Описание бота](packages/medvemodem-bot/README.md).

</details>

<details>
<summary><b>Консоль</b></summary>

```sh
medvemodem list                 # модемы и их device-id
medvemodem show <device-id>     # всё о модеме
medvemodem top --lang ru        # живой экран в терминале
medvemodem events <device-id>   # журнал событий
```

[Клавиши и параметры экрана](docs/CONSOLE.md).

</details>

## Если что-то не работает

1. В LuCI откройте модем → «Диагностика» → «Отчёт о модеме» и соберите отчёт. Без LuCI — по SSH: `medvemodem diag profile <device-id> --stdout > report.json`.
2. **Откройте файл и просмотрите его.** IMEI, IMSI, ICCID, номера, пароли и тексты SMS в отчёт не попадают, но обращения на GitHub видны всем.
3. [Создайте обращение](https://github.com/Medvedolog/medvemodem/issues/new?template=new-modem.yml): модель модема и роутера, версии OpenWrt и MedveModem, что происходит. Приложите отчёт; если GitHub не принимает `.json`, упакуйте его в `.zip`.

Так же можно помочь добавить модем, которого нет в списке: профиль составляется по такому отчёту.

## Чего пока нет

- **Загрузка и удаление профилей eSIM.** Появятся в Alpha 2, она уже проверяется на стенде. Пока загружайте профиль с телефона через приложение карты.
- **Новый вид страниц** — тоже в Alpha 2.
- **Модемы Huawei HiLink с новым способом входа (RSA)**: сигнал и SMS с них не читаются, модем отвечает «нужен пароль».

## Как устроено

![Схема MedveModem: LuCI, консоль и Telegram-бот обращаются к движку medvemodemd; у каждого модема ровно один исполнитель — ModemManager, QModem, сам MedveModem или веб-интерфейс модема](docs/img/architecture-ru.svg)

- **Один хозяин у каждого модема.** MedveModem выбирает, кто управляет модемом, и не пускает к нему остальных. [Кто и когда трогает модем](docs/MODEM-OWNERSHIP.md).
- **Модем описан данными, а не кодом.** Порты, команды и разрешённые шаги восстановления лежат в профиле JSON.
- **Ваши настройки сети не перезаписываются.** Служба меняет только своё, и каждое изменение можно откатить.
- **IMEI, ICCID и IMSI не хранятся.** Модем и SIM-карта узнаются по хешу с солью.

## Документация

| Для владельца роутера | Для разработчика |
|---|---|
| [Краткая инструкция](docs/USER-GUIDE.md) | [ubus API](docs/UBUS-API.ru.md) |
| [Полное руководство](docs/MANUAL.md) | [Сборка из исходников](docs/BUILDING.md) |
| [Установка](docs/INSTALL.md) и [зависимости](docs/DEPENDENCIES.md) | [Архитектура профилей](docs/PLUGIN-ARCHITECTURE.ru.md) |
| [Telegram-бот](packages/medvemodem-bot/README.md) | [Вход для приложений](docs/APP-ACCESS.md) |
| [Белые списки](docs/WHITELISTS-RU.md) | [Зоопарк модемов](docs/modem-zoo/README.md): AT-команды и заметки с форумов |

[Все документы](docs/README.md)

## Лицензия

GPL-3.0-only ([LICENSE](LICENSE)). Пакет `medvemodem-lpac` содержит `lpac` на условиях собственных лицензий `lpac`. MedveModem — независимая разработка: чужой код не
заимствовался, у других проектов изучалось только поведение. Часть данных APN взята из открытого проекта под GPL-3.0: [`profiles/apn/NOTICE`](profiles/apn/NOTICE).

## Спасибо сообществу

MedveModem вырос на опыте людей, которые годами настраивают модемы на OpenWrt. Спасибо всем, кто делится своими наработками и помогает нам проверять их на реальных устройствах.

- Создателям и разработчикам [OpenWrt](https://openwrt.org/) — за открытую платформу, на которой работает MedveModem.
- Создателям и разработчикам [ModemManager](https://modemmanager.org/) — за единый способ управлять модемами разных производителей в Linux.
- Константину Шевлакову ([koshev-msk](https://github.com/koshev-msk)) — за [modemfeed](https://github.com/koshev-msk/modemfeed), коллекцию пакетов для подключения и диагностики модемов в OpenWrt.
- Fildunsky, автору [luci-app-5gmodem](https://github.com/fildunsky/luci-app-5gmodem), — за открытые заметки о сотнях модемов и сбоях в реальной эксплуатации.
- Разработчикам [QModem](https://github.com/FUjr/QModem) — за менеджер, с которым MedveModem умеет мирно сосуществовать.
- Команде ROOter — за собранную за долгие годы коллекцию скриптов.
- Авторам Routerich и automodem — за пример того, как сделать работу с модемом на роутере простой и понятной.
- Участникам 4PDA и Telegram-чатов — за журналы работы, выводы `lsusb` и терпение.
- Тестировщикам MedveModem — за отчёты, без которых половина исправлений не состоялась бы.

Мы изучили и систематизировали этот опыт без заимствования чужого кода. Подробности собрали в [зоопарке модемов](docs/modem-zoo/README.md).

---

## In English

[Modem Zoo · Models, ports and AT commands](docs/modem-zoo/README.en.md)

**USB modems on an OpenWrt router that find their own way back online.**

MedveModem recognises the modem, creates its interface, finds the APN from the SIM, and connects. It checks that the internet really works, repairs the link
step by step using only the steps that are safe for that model, and moves traffic to a backup channel and back. Signal, SMS, USSD and data limits are in LuCI,
in a Telegram bot, and in the console. It works on top of ModemManager, QModem and OpenWrt's own tools, and keeps them off each other's modems.

**[▶ Live demo](https://medvedolog.github.io/medvemodem/) · [Quick start](docs/USER-GUIDE.en.md) · [Installation](docs/INSTALL.en.md) · [Manual](docs/MANUAL.en.md) · [Changelog](docs/CHANGELOG.en.md) · [Screenshots](screenshots/README.md) · [All documents](docs/README.md)**

> [!WARNING]
> **Alpha software.** Keep another way into the router: cable, Wi-Fi or a serial console. The modem link may drop during an upgrade.

### Install

OpenWrt **24.10** or **25.12** on `aarch64_cortex-a53`, `aarch64_generic`, `x86_64` or `mipsel_24kc`. As `root` over SSH:

```sh
wget -O /tmp/medvemodem-install.sh https://raw.githubusercontent.com/Medvedolog/medvemodem/main/medvemodem-install.sh && sh /tmp/medvemodem-install.sh
```

The installer picks the newest release for your router, verifies its checksums and warns about other modem managers. The Telegram bot is offered separately.
Then open **Modem → MedveModem** in LuCI. The interface is in English or Russian, following LuCI's language.

### Modems

Tested on real routers: Foxconn T99W175, Dell DW5821e (T77W968), Fibocom FM350-GL, Quectel EP06, Huawei E3372 (HiLink) and E171, MegaFon M150-4, UZ801,
ZTE MF100, Android and iPhone tethering. About a hundred more are recognised but not tested; risky actions are off for them.
[Full list with USB IDs](docs/SUPPORTED-MODEMS.md) (in Russian).

### If something does not work

Open the modem → **Diagnostics → Modem report**, build the report and **read it before posting: issues are public**. Then
[open an issue](https://github.com/Medvedolog/medvemodem/issues/new?template=new-modem.yml) with the modem and router models, the OpenWrt and MedveModem versions and what happens.

### Not there yet

Downloading and deleting eSIM profiles, and the redesigned pages, come with Alpha 2. Switching between profiles already on the chip works now.

### How it works

![MedveModem diagram: LuCI, the console and the Telegram bot talk to the medvemodemd engine; each modem has exactly one executor — ModemManager, QModem, MedveModem itself, or the modem's web UI](docs/img/architecture-en.svg)

License: GPL-3.0-only ([LICENSE](LICENSE)); an independent implementation, no code copied from the projects studied.

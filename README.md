<div align="center">

# 🐻 MedveModem

**YAMMM - Yet Another MedveModem Manager**  
**A profile-driven, multi-modem orchestration engine for OpenWrt.**  

*Медвемодемный менеджер - управление USB-модемами с резервированием каналов и восстановлением связи.*

[![Build](https://github.com/Medvedolog/medvemodem/actions/workflows/build.yml/badge.svg)](https://github.com/Medvedolog/medvemodem/actions/workflows/build.yml)
[![License: GPLv3](https://img.shields.io/badge/license-GPL--3.0--only-blue.svg)](LICENSE)
![Status: Alpha](https://img.shields.io/badge/status-alpha-orange.svg)
![OpenWrt](https://img.shields.io/badge/OpenWrt-24.10%20%7C%2025.12-00B5E2.svg)

**[🇷🇺 Русский](#русское-описание) · [🇬🇧 English Quick Start](docs/USER-GUIDE.en.md) · [English overview](#english-overview)**

**RU: [Установка](docs/INSTALL.md) · [Краткая инструкция](docs/USER-GUIDE.md) · [Руководство](docs/MANUAL.md) · [История изменений](docs/CHANGELOG.md) · [Белые списки оператора: настройка](docs/WHITELISTS-RU.md)**  
**EN: [Installation](docs/INSTALL.en.md) · [Quick Start](docs/USER-GUIDE.en.md) · [Full Manual](docs/MANUAL.en.md) · [Changelog](docs/CHANGELOG.en.md)**  
**[Documentation / Документация](docs/README.md) · [Telegram bot: architecture & screen layouts / Архитектура и макеты Telegram-бота](docs/BOT-ARCHITECTURE.md) · [Supported modems / Поддерживаемые модемы](docs/SUPPORTED-MODEMS.md) · [Modem Zoo / Зоопарк модемов](docs/modem-zoo/README.md) · [ubus API](docs/UBUS-API.md) · [Releases](https://github.com/Medvedolog/medvemodem/releases)**

[Отправить диагностику](#если-модем-неизвестен-или-не-работает--diagnostic-report)

**[Screenshots / Скриншоты интерфейса — 12 изображений](screenshots/README.md)**

[![MedveModem LuCI: главные карточки модемов, резервные каналы и состояние связи](screenshots/01-modems-cards.png)](screenshots/README.md)

</div>

> [!WARNING]
> **Alpha software / Альфа-версия.** Не устанавливайте на роутер без резервного способа доступа. CI artifacts are test builds, not a guarantee of production readiness.

## Quick install / Быстрая установка (SSH)

On **OpenWrt 24.10 (opkg/IPK)** or **25.12 (apk/APK)**, log in as `root` over SSH and run:

```sh
wget -O /tmp/medvemodem-install.sh https://raw.githubusercontent.com/Medvedolog/medvemodem/main/medvemodem-install.sh && sh /tmp/medvemodem-install.sh
```

**RU:** Установщик выбирает **самый новый опубликованный релиз MedveModem, включая prerelease** (не `/releases/latest`, который пропускает предварительные выпуски). Отдельные релизы QModem и черновики игнорируются. Перед установкой проверяются SHA256, зависимости, обнаруженные сторонние менеджеры модемов и риск потери SSH при перезапуске связи. Бот предлагается отдельно; другие менеджеры не удаляются автоматически. Для установки конкретной версии: `sh /tmp/medvemodem-install.sh --tag v0.16.0-alpha1-r7 --install`.

**EN:** The installer selects the **newest published MedveModem release, stable or pre-release**; draft and separate QModem releases are excluded. It verifies checksums, dependencies and modem-controller conflicts. Optional Telegram bot installation is confirmed separately. Use `--tag v0.16.0-alpha1-r7` to pin a specific version. Keep wired/serial recovery access; an active modem WAN may disconnect during an upgrade.

[Подробно / Full installation instructions](docs/INSTALL.md) · [Latest releases](https://github.com/Medvedolog/medvemodem/releases)

## English overview

**[Quick Start (EN)](docs/USER-GUIDE.en.md) · [Installation (EN)](docs/INSTALL.en.md) · [Full Manual (EN)](docs/MANUAL.en.md) · [Telegram bot architecture and screen layouts](docs/BOT-ARCHITECTURE.md)**

MedveModem is a modem orchestration engine for OpenWrt 24.10 / 25.12, with a C daemon, LuCI interface, CLI/TUI and optional Telegram bot. It coordinates modem ownership across ModemManager, QModem and native QMI/MBIM/AT paths; supervises connectivity, failover and staged recovery. The hardware knowledge base covers device profiles, modem-specific quirks and field reports.

**Why it exists.** A modem in a router tends to go wrong in familiar ways: it comes and goes, LuCI says "connected"
while there is no internet, a reboot gives it another port and someone else's settings, and ModemManager, QModem and
firmware scripts fight over the same ports. MedveModem recognises the model, picks the one program that drives it,
creates the interface, finds the APN from the SIM and connects; then it checks that the internet really works and
repairs it step by step with only the steps that are safe for that model, and moves the traffic to a backup channel
and back. It stands on what OpenWrt already has (ModemManager, QModem, `uqmi`, `umbim`, `netifd`) and on a knowledge
base built from field reports. What is new in its design: one owner per modem (an arbiter, not one more manager),
a modem model as data (a JSON profile with its ports, AT dialect and allowed recovery steps), `netifd` changes as
transactions with rollback, identity by salted keys instead of the USB port, one C service with thin front ends.
Supported models and what was checked on hardware: [docs/SUPPORTED-MODEMS.md](docs/SUPPORTED-MODEMS.md).

**eSIM in Alpha 1:** Use **Diagnostics → Check for an eSIM** to detect an embedded eUICC or removable UICC/9eSIM; the **eSIM** tab reads EID and installed profiles and can **switch between existing profiles**. Until **Alpha 2**, download new profiles to the chip using a compatible phone and its card app (or EasyEUICC/OpenEUICC on Android). MedveModem does not yet download or delete eSIM profiles.



## Русское описание

# MedveModem

USB-модем на роутере с OpenWrt, который работает сам: подключается, держит связь, чинит и переключает интернет на
другой канал, если этот упал. Для OpenWrt 24.10 и 25.12: служба, веб-интерфейс LuCI, консоль и Telegram-бот.

## Зачем

**Как это бывает обычно.** Воткнуть модем в роутер просто, а дальше начинается: модем то есть, то нет; вдруг интернет
пропал, а в LuCI всё «подключено» или не реагирует на команды; после перезагрузки модем внезапно получает другой порт и чужие настройки; два модема
путаются; SMS и баланс — только через AT-консоль в командной строке, с драками за ком-порты. Часто модемом пытаются управлять сразу несколько служб —
ModemManager, QModem, ash скрипты — зачастую, они дерутся, и связь рвётся без видимой причины. А главное - в логах полная чехорда и причин понять затруднительно. 

**Как это у MedveModem'а.** Вы вставляете модем — он узнаёт модель, сам решает по профилю, кто им управляет, создаёт интерфейс,
подбирает APN по SIM-карте и подключается. Дальше следит, что интернет действительно есть (а не только «сессия
поднята»), и, если нет, лечит по шагам: от мягкой перерегистрации в сети до переподключения USB — ровно теми шагами,
которые безопасны для этой модели. Несколько модемов и проводной WAN — это каналы с приоритетом: упал основной — трафик
ушёл на резервный, восстановился — вернули обратно. Сигнал, соты, SMS, USSD, лимиты трафика, eSIM, оповещения в Telegram —
на одной странице для каждого модема.

**На чём стоит.** MedveModem не придумывает заново заново то, что в OpenWrt уже обкатано и является стандартом для модемной оркестрации. Подключение ведут проверенные
инструменты: ModemManager, QModem, `uqmi`, `umbim`, `netifd` и протоколы самой OpenWrt; MedveModem решает, какой из
них взять для конкретной модели, и не подпускает к модему остальных. Знания о модемах — из базы, собранной по документации
производителей, форумам, Telegram-чатам и опыту других проектов, а главное — по отчётам с настоящих роутеров (список
моделей — [docs/SUPPORTED-MODEMS.md](docs/SUPPORTED-MODEMS.md)).


- **Один владелец у каждого модема.** Не ещё один менеджер рядом с остальными, а арбитр: для каждого модема выбран
  ровно один исполнитель (ModemManager, QModem, сам MedveModem или веб модема-роутера), остальные к его портам не
  допускаются — через блокировки ModemManager, настройки QModem и правила udev. Заморозка модема — руки прочь для всех.
- **Модель модема — данные, а не код.** Что умеет модель, какие у неё порты, какой AT-диалект и какие шаги
  восстановления ей разрешены, записано в профиле (JSON). Новый модем — это профиль и тест, а не правка службы;
  непроверенной модели всё, что меняет модем, по умолчанию запрещено.
- **Настройки сети — транзакциями.** Интерфейсы `netifd` создаются и меняются как транзакции с журналом и откатом:
  служба помнит, что записала сама, и не трогает того, что вы поправили руками.
- **Модем узнаётся сам по себе, а не по порту.** Имя и настройки держатся за серийным номером, солёным хэшем IMEI или
  SIM-карты; сами IMEI, ICCID и IMSI не хранятся. Переставили модем в другой порт — настройки поехали за ним.
- **Одна служба, тонкие интерфейсы.** Движок `medvemodemd` — один процесс на C с API в ubus. LuCI, консоль и бот
  только показывают и просят: модем трогает одна служба, поэтому они не мешают друг другу. ModemManager служба сама
  не перезапускает никогда — только по кнопке администратора (подробно — [«Кто и когда трогает модем»](#кто-и-когда-трогает-модем)).

Языки: LuCI — английский и русский (по языку LuCI), бот — русский или английский (в его настройках), консоль и
системный журнал — английский (`medvemodem top --lang ru` — по-русски).

## Как устроено

![Схема MedveModem: интерфейсы (LuCI, консоль, Telegram-бот) обращаются к движку medvemodemd через ubus; у каждого модема ровно один исполнитель — ModemManager, QModem, сам MedveModem или веб модема](docs/img/architecture-ru.svg)

Движок `medvemodemd` — один процесс на C. LuCI, консоль и бот работают только через его API в ubus и сами модем не
трогают. Ядро движка находит модемы, назначает каждому одного владельца, держит подключение, проверяет связь,
переключает каналы и чинит связь по шагам; остальное (SMS, радио, веб модема, лимиты, режим белых списков) — в
отдельных модулях. Долгие и внешние действия выполняют помощники в отдельных процессах. Подробнее — в
[руководстве](docs/MANUAL.md), разделы 2 и 11.

## Что умеет

**Модемы и подключение**
- Узнаёт модем по профилю: 100 профилей — Foxconn T99W175, T77W968 (Dell DW5821e), T77W676, Fibocom FM350-GL и
  XMM, Quectel, Sierra EM74xx, SIMCom SIM7600, Telit FN990 и LM960, Huawei (в том числе HiLink E3372), ZTE,
  MegaFon MF150-4/M150-4, Yota (LU150, Gemtek WLTUBA), UFI-свистки (UZ801), телефоны Android и iPhone в режиме модема, а также общие профили QMI,
  MBIM, NCM и HiLink.
- Недостающее для модема (драйвер ядра, ModemManager, umbim/uqmi, usb-modeswitch) называет и ставит кнопкой;
  рядом — та же команда для SSH.
- Один владелец у модема: ModemManager, QModem или сам MedveModem напрямую (QMI через uqmi, MBIM через umbim,
  набор номера по AT). Выбор — по профилю модема или вручную, «Способ управления».
- Имя и настройки закрепляются за модемом после перезагрузки, переподключения USB и смены композиции: по серийному
  номеру, а у клонов без номера — по хэшу IMEI (сам IMEI не хранится).
- APN подбирается по SIM-карте; интерфейсы netifd создаются и меняются транзакциями с откатом. TTL 64 для
  тарифов «для смартфона», конфигурация USB модуля (QMI или MBIM у DW5821e).
- [Порты модема получают роли](screenshots/06-usb-tree.png) (управление, AT, данные, служебные); в служебные порты AT никогда не шлётся, AT-порт
  выдаётся по аренде с проверкой владельца.
- Модемы-роутеры (Huawei HiLink, ZTE, MF150-4, UFI): сигнал, оператор, SMS, USSD и перезагрузка через их
  веб-интерфейс, сама страница открывается через роутер. Телефон в режиме модема — своей карточкой.
- Две SIM: переключение слота.
- Заморозка модема: ни одна служба его не трогает, пока его не разморозят.

**Несколько каналов**
- [Приоритет модемов](screenshots/08-uplink-matrix.png), «Сделать основным» без обрыва соединений.
- Переключение интернета на работающий канал (модем, провод, Wi-Fi) с [проверкой доступности через каждый канал](screenshots/12-site-access-speed-check.png);
  DNS следует за трафиком; каналы «только вручную».
- Лимиты трафика SIM с предупреждением и переводом канала в резерв.
- Трафик и скорость каждого модема за 5 минут, час и сутки (средняя и пиковая); пик с загрузки роутера — в
  таблице каналов. Сколько модем был без интернета за день.

**Восстановление**
- [Лестница шагов](screenshots/04-diagnostics-recovery.png): обновить сведения → переподключить сессию → освободить порты → перезапустить поиск сети →
  перезагрузить модем → перезапустить драйвер → переподключить по USB → сбросить питание USB. Каждый шаг — только
  если профиль модема его разрешает, с лимитами и паузами.
- Распознаёт [«белые списки» оператора](screenshots/09-whitelists.png), модем без SIM, зависший канал данных, нехватку питания USB, зависший
  драйвер USB-сети, сбои ядра роутера и не перезапускает модем, когда перезапуск не поможет.

**Сеть, сигнал, SMS**
- Режим сети и диапазоны с автоматическим откатом, если связь пропала; привязка к соте; [история сигнала с лентой по несущим](screenshots/03-network-signal.png); [агрегация](screenshots/05-carrier-aggregation.png), соседние соты, уровни по антеннам, температура модема.
- SMS (склейка длинных, вид мессенджера, адресная книга, экспорт, пересылка в бот, ntfy или webhook; заполненная
  память модема разгружается в архив на роутере) и USSD с кодами оператора; что модель не умеет (USSD у FM350),
  сказано заранее.
- **eSIM (встроенная eUICC, UICC/9eSIM):** на вкладке «Диагностика» есть кнопка «Проверить eSIM» для обнаружения чипа. Во вкладке «eSIM» можно прочитать EID, память и установленные профили, а также **переключиться на другой уже загруженный профиль**. До **Alpha 2** загрузку новых профилей на eUICC/UICC/9eSIM выполняйте через совместимый телефон и приложение карты (например, 9eSIM/eSIM.me, EasyEUICC или OpenEUICC на Android); загрузка и удаление профилей средствами MedveModem пока недоступны.

**Диагностика**
- Первое сломанное звено цепочки «устройство → SIM и сеть → сеанс → интернет → DNS».
- Проверка подмены DNS оператором и доступа к сервисам через конкретный канал; подсказки из журнала
  ModemManager; журнал событий модема.
- Отчёт для поддержки одной кнопкой: IMEI, ICCID, номера, тексты SMS и пароли в него не попадают. Если модель
  известна не полностью (общий или семейный профиль, профиля нет), карточка и страница модема так и говорят и
  предлагают собрать отчёт: в нём состав USB, решение движка и ответы модема на запросы модели и режима USB
  (только если AT-порт у MedveModem) — по нему добавляется профиль.

**Интерфейсы**
- **LuCI** («Модем» → «MedveModem»): обзор модемов [карточками](screenshots/01-modems-cards.png) или [таблицей](screenshots/11-modems-table.png) с действиями над выбранными, [страница модема с вкладками](screenshots/02-modem-overview.png), настройки, три уровня подробности, переключатель «Скрыть идентификаторы», строка на модем
  в [«Состояние» → «Обзор»](screenshots/10-openwrt-status.png).
- **Telegram-бот** (отдельный пакет, [описание](packages/medvemodem-bot/README.md), [архитектура и макеты экранов](docs/BOT-ARCHITECTURE.md)):
  оповещения и сводка за сутки, карточки модемов, входящие SMS, тест блокировок, журнал файлом; по желанию —
  управление модемами. Подключается к Telegram напрямую, через прокси (в том числе podkop) или через любой модем и при
  блокировке переключает маршрут.
- **Консоль**: команды `medvemodem` и экран `medvemodem top` (он же `medvemodem tui`) — см. [«Консольный экран»](#консольный-экран-medvemodem-top).

## Консольный экран `medvemodem top`

TUI для SSH и последовательной консоли: обычные ANSI-коды без curses, работает на любом роутере и в окне от
80 колонок. Всё берёт у движка через ubus, как LuCI: сам порты модема не открывает и ничего не определяет.
Обновляется каждые 2 секунды.

```sh
medvemodem top                  # все модемы (то же — medvemodem tui)
medvemodem top <device-id>      # сразу страница модема (Esc — выход)
medvemodem top --lang ru        # по-русски (или MEDVEMODEM_LANG=ru, или клавиша L на экране)
medvemodem top --once           # один кадр без управления терминалом — для скриптов и отчётов
```

Ключи: `--once` (в нём IMEI, ICCID, IMSI, номер, TAC и CID скрыты; показать — `--show-identifiers`),
`--no-color`, `--ascii` (без псевдографики), `--width N`.

**Список модемов** — приоритет, модем, состояние, оператор, сеть, роль (основной или резервный), сигнал.
- `↑↓` или `j`/`k` — выбор, `Enter` или `1`–`9` — открыть модем, `r` — обновить.
- `d` — активировать или деактивировать модем (отключение — с подтверждением).
- `z` — заморозить модем (с подтверждением) или разморозить.
- `[` `]` — переставить модем в приоритете, `P` — применить порядок, `Esc` — отменить. Первый — основной канал.
- `x` — исключения автопереключения: каналы (модемы, провод, Wi-Fi), которые автопереключение не делает
  основными. `Пробел`, `Enter` или номер — отметить, `P` — применить, `Esc` — выйти без сохранения. Если список
  тем временем поменяли в LuCI или в боте, черновик не применяется, а начинается заново с нового списка.

**Страница модема** — три вкладки, как в LuCI, переключаются `Tab` и `Shift-Tab`:
- «Обзор»: соединение и цепочка, адреса и шлюз, сеть, сигнал, последние события.
- «Радио»: сеть, сота, базовая станция и расстояние до неё по TA, несущие (агрегация), соседние соты, антенны,
  режим сети и диапазоны.
- «Сервис»: SIM, устройство (прошивка, IMEI, кто управляет), состояние восстановления и шаги `1`–`8`
  (недоступные для модема отмечены, всё, что рвёт связь, — после `y`), `M` — перезапустить ModemManager.
- `c` — проверить связь, `d` — активировать или деактивировать, `z` — заморозить или разморозить.
- `↑↓` — прокрутка, `Esc` — назад, `q` — выход, `L` — сменить язык.

SMS в консольном экране пока нет — они в LuCI и в боте.

## Кто и когда трогает модем

У каждого модема один владелец: ModemManager, QModem или сам MedveModem (QMI, MBIM, набор по AT). Остальных к
модему не пускают. Ниже — что именно происходит с каждой службой на всём пути: от загрузки роутера до остановки
движка.

**Загрузка и появление модема**
1. Роутер загружается. Если профиль модема запрещает ModemManager опрашивать служебные порты, ModemManager читает
   правило `/lib/udev/rules.d/78-mm-medvemodem.rules` (по серийному номеру USB) ещё до первого устройства.
2. Движок стартует, обходит USB, узнаёт модем по профилю и выбирает владельца. ModemManager к этому моменту может
   ещё запускаться: движок смотрит на него сразу и ещё дважды позже.
3. Если ModemManager успел занять порты модема, который ему не принадлежит (повтор событий из его кэша при старте),
   движок забирает эти порты обратно.

**Модемом владеет ModemManager**
- Интерфейс создаётся с `proto modemmanager` и `disable_modem 0`: при отключении интерфейса модем остаётся в
  сети, SMS и USSD работают.
- Если ModemManager так и не взял модем, движок ещё раз сообщает ему о портах — до трёх раз на одно подключение
  модема, не чаще чем раз в 30 секунд, и не пока ModemManager его опрашивает.
- Шаги восстановления «перезапустить поиск сети» и «перезагрузить модем» идут через ModemManager
  (`mmcli --disable/--enable`, `--reset`) и только для модемов, которыми он владеет.
- Шаги «перезапустить драйвер», «переподключить по USB», «сбросить питание USB» заставляют модем появиться
  заново; ModemManager находит его сам, как при подключении.

**Модемом владеет QModem или сам MedveModem**
- Пока ModemManager работает, на такой модем держится `mmcli --inhibit-device`, и ModemManager его не трогает.
  Если блокировка оборвалась, движок ставит её снова с паузой от 5 секунд до 5 минут.
- QModem: при смене настроек движок делает `qmodem_network reload` — набор других модемов не прерывается.
  Полный `restart` QModem рвёт все соединения вместе с LAN, поэтому он только по кнопке и после предупреждения.
- Если в секции QModem указан AT-порт другого модема, движок исправляет его и запускает набор заново.

**Заморозка**
- Движок перестаёт трогать модем: не подключает, не чинит, не шлёт AT, не трогает драйвер.
- QModem получает `enable_dial 0`, его процесс набора для этого модема убирается.
- ModemManager блокируется на этом модеме, а порты убираются из его кэша. Если модем переподключится по USB,
  скрипт hotplug уберёт порты снова раньше, чем ModemManager их опросит.
- После разморозки всё возвращается: QModem снова набирает, ModemManager снова узнаёт о портах.

**Перезапуск ModemManager**
- Сам движок его не перезапускает никогда: это задело бы все модемы на роутере.
- Администратор может перезапустить его кнопкой в [настройках LuCI](screenshots/07-service-status.png) или клавишей `M` в `medvemodem top`, с подтверждением. Порядок: остановить, дождаться,
  пока старый процесс завершится (иначе новый простаивает около 95 секунд), запустить.
- Не чаще раза в 5 минут и не во время шага восстановления. После перезапуска автоматическое восстановление ждёт
  3 минуты, блокировки ставятся сразу заново.
- Установщик компонентов включает и запускает ModemManager, только если тот не работал; работающий не
  перезапускается.

**Выключение MedveModem**
- `service off`: движок останавливается и не стартует при загрузке; ModemManager и QModem продолжают работать и
  забирают модемы, как будто MedveModem нет.
- `service off others`: вместе с движком останавливаются и выключаются ModemManager и службы QModem. `service on
  others` запускает ровно те, что были остановлены.
- При остановке движка блокировки ModemManager снимаются, и ему заново сообщают о портах — модемы возвращаются к
  нему.

## Что проверено на стенде

Стенды автора и тестеров: Orange Pi Zero 3 и NanoPi R3S (OpenWrt 25.12, ModemManager 1.24), GL-MT6000 и другие
mediatek/filogic, Nokia XG-040G-MD (Airoha AN7581, снапшот), x86_64.

| Модем | Как работает | Итог |
|---|---|---|
| Foxconn T99W175 | QMI под ModemManager | подключение, сигнал с 5G, восстановление, SMS, USSD (в LTE — с уходом в 3G) |
| Dell DW5821e (T77W968) | MBIM под ModemManager | подключение, сигнал, SMS, USSD (в LTE — через AT) |
| Fibocom FM350-GL | сам MedveModem: набор по AT, данные по RNDIS | подключение, сигнал, SMS; USSD прошивка не поддерживает; нужен `kmod-usb-net-rndis` |
| Quectel EP06 | QMI под ModemManager | подключение, сигнал; USSD не подтверждён |
| Huawei E3372 (HiLink) | режим роутера | подключение, сигнал, SMS, USSD, перезагрузка через веб модема |
| MegaFon MF150-4 / M150-4, UZ801 | режим роутера | сигнал, оператор, SMS через веб модема |
| Huawei E171 | под ModemManager, после выхода из режима флешки | подключение (2G), SMS |
| ZTE MF100 (3G) | PPP под ModemManager 1.24 | подключение сразу после подключения модема, без ручных команд (r163) |
| Телефоны Android и iPhone | режим модема по USB | подключение, своя карточка |

Остальные модели из каталога опознаются и получают безопасные настройки; всё, что меняет модем, для них выключено
до проверки на стенде.

## Установка и обновление

**Зависимости APK/OPKG:** [полная таблица по всем пакетам, включая QModem](docs/DEPENDENCIES.md). Минимальная пара — `medvemodem` (требует `libjson-c`, `jsonfilter`, `modemmanager`, `qmi-utils`) + `luci-app-medvemodem` (требует `luci-base` и строго совпадающую версию движка). Для Telegram-бота нужны `ucode` и его модули, `curl`, `ca-bundle`, `jq`; для lpac — `libcurl`; QModem зависит от отдельного набора USB `kmod-*` и вспомогательных пакетов. `apk`/`opkg` подтягивают зависимости из feeds текущей прошивки; **не устанавливайте всё принудительно и не смешивайте модули разных ядер**.



**[Полная инструкция: структура релизов, обязательные и опциональные пакеты](docs/INSTALL.md)** · **[English installation / release layout](docs/INSTALL.en.md)**

Скачайте **один** архив MedveModem для своего `DISTRIB_ARCH` и точной версии OpenWrt (`24.10.8` или `25.12.6`) со страницы [Releases](https://github.com/Medvedolog/medvemodem/releases). Архив `medvemodem-<версия>-<архитектура>-<версия OpenWrt>.tar.gz` содержит обязательные `medvemodem` + `luci-app-medvemodem` **одной версии**, а также опциональные Telegram-бот с LuCI и lpac для eSIM. **Не устанавливайте все пакеты из архива подряд.** Выбирайте дополнительные компоненты только по потребности.

```sh
# Распакуйте только свой архив в отдельный каталог, затем:
# OpenWrt 25.12.6 (APK)
apk update
apk add --allow-untrusted ./medvemodem-0*.apk ./luci-app-medvemodem-*.apk

# ИЛИ OpenWrt 24.10.8 (IPK)
opkg update
opkg install ./medvemodem_*.ipk ./luci-app-medvemodem_*.ipk
```

**QModem устанавливается отдельно и не обязателен**: [постоянный выпуск QModem 3.3.0_p20261108-r1](https://github.com/Medvedolog/medvemodem/releases/tag/qmodem-3.3.0_p20261108-r1) содержит шесть архивов под три архитектуры и линии OpenWrt 24.10/25.12 плюс `SHA256SUMS`. Его можно установить через «Модем» → «MedveModem» → «Настройки» → «Диагностика и компоненты», если нужен исполнитель QModem. Чужой LuCI QModem в комплект не входит. Здесь же по необходимости ставятся ModemManager, драйверы, umbim/uqmi и lpac.

Обновление MedveModem из LuCI заменяет движок и его LuCI совместной версией; Telegram-бот и его LuCI обновляются только при наличии установленного бота. Канал `bench` видит `bench-v*`, канал `release` — `v*` (включая `v0.16.0-alpha1-r*`). Проверка новых версий и запуск установки выполняются из LuCI **по действию администратора**; бесконтрольное фоновое обновление не предполагается. У QModem отдельный установщик, скачивающий закреплённую сборку с проверкой SHA256. Сохраняйте резервный доступ к роутеру.

## Первые шаги

- LuCI: «Модем» → «MedveModem» → «Модемы». Модем появляется сам; если интерфейса для него ещё нет, его создаёт
  кнопка «Подключить» (или автоподключение в «Настройках»).
- Консоль:

  ```sh
  medvemodem list                 # модемы и их device_id
  medvemodem show <device-id>     # всё о модеме
  medvemodem top                  # экран в реальном времени (TUI; --lang ru — по-русски)
  medvemodem events <device-id>   # журнал событий модема
  medvemodem diag profile <device-id> --stdout > report.json   # отчёт для разбора
  ```

## Если модем неизвестен или не работает / Diagnostic report

Если MedveModem **не распознал модель, определил её только по общему профилю или не может установить соединение**, отправьте диагностический пакет разработчикам — это помогает исправить профиль, обнаружить неподходящий драйвер или разобраться с ошибкой подключения.

1. Откройте LuCI: **«Модем» → «MedveModem» → выберите модем → «Диагностика» → «Отчёт о модеме» → «Собрать отчёт для разбора»**. Сохраните сформированный файл `.json` на телефон или компьютер.
2. Если LuCI недоступен, по SSH выполните `medvemodem list`, затем `medvemodem diag profile <device-id> --at --stdout > report.json` (замените `<device-id>` идентификатором модема из списка). Если модем вообще не обнаружен, укажите это в Issue и приложите доступные сведения об USB-устройстве и журнал ошибок.
3. **Откройте [GitHub Issues → «Новый модем»](https://github.com/Medvedolog/medvemodem/issues/new?template=new-modem.yml)**. Укажите модель и прошивку модема, модель роутера, версию OpenWrt и MedveModem, что работает и на каком этапе возникает ошибка.
4. **Прикрепите файл отчёта в поле «Отчёт»** через скрепку/перетаскивание. Если GitHub не принимает `.json`, упакуйте его в `.zip` и прикрепите архив. Дождитесь загрузки вложения, затем отправьте Issue. При необходимости дополните сообщение выводом `logread -e medvemodem` и `logread -e ModemManager`, предварительно проверив их содержимое.

Для незнакомой модели, если установлен `medvemodem-bench`, дополнительно можно приложить архив из `/tmp`, созданный командой `medvemodem-bench probe --at`: она только считывает сведения и не переключает режимы модема. Перед отправкой также проверьте содержимое архива.

Отчёт штатно скрывает IMEI, IMSI, ICCID, номера телефонов, пароли, PIN и тексты SMS, а серийный номер заменяет хешем. **Перед публикацией всё равно откройте файл и проверьте его: Issue и вложения публичны.** Не прикладывайте конфигурации с токенами или паролями.

*English:* If your modem is unknown, partially recognized or cannot connect, open **MedveModem → modem → Diagnostics → Modem report**, save the generated JSON, then [create a New modem issue](https://github.com/Medvedolog/medvemodem/issues/new?template=new-modem.yml) and attach the report (ZIP it if JSON attachments are rejected). Include your modem and router models, OpenWrt/MedveModem versions, symptoms and reproduction steps. **Review the report for sensitive data before submitting a public issue.**

## Чего пока нет

- eSIM: **загрузка новых и удаление имеющихся профилей непосредственно из MedveModem** (планируется в Alpha 2). **Обнаружение eSIM, чтение и переключение между уже записанными профилями доступны сейчас.**
- Вход в веб-интерфейс Huawei HiLink серии B с новым входом (RSA): модем отвечает «нужен пароль».
- SMS в консольном экране `medvemodem top`.

## Документация

- [Установка](docs/INSTALL.md) · [краткая инструкция](docs/USER-GUIDE.md) · [подробное руководство](docs/MANUAL.md);
- [История изменений](docs/CHANGELOG.md);
- [Сборка из исходников](docs/BUILDING.md);
- [ubus API движка](docs/UBUS-API.md);
- [Поддерживаемые модемы](docs/SUPPORTED-MODEMS.md): все профили с USB ID и что проверено на железе;
- [Каталог модемов (Modem Zoo)](docs/modem-zoo/README.md): модели, композиции USB, AT-команды, заметки с форумов и
  из Telegram;
- [Архитектура профилей](docs/PLUGIN-ARCHITECTURE.md) · иерархия источников ·
  происхождение каталога;
- [Telegram-бот](packages/medvemodem-bot/README.md);
- [LuCI под любой темой](docs/LUCI-THEMES.md).

## Разработка

- Движок — C (libubox, ubus, uci, json-c), LuCI — JavaScript, бот — ucode.
- Пакеты собираются в официальном OpenWrt SDK: `tools/build.sh <архитектура> <версия>` ([BUILDING](docs/BUILDING.md)).
  GitHub Actions собирает их на каждый push в `main` и на каждый pull request для aarch64_cortex-a53, aarch64_generic,
  x86_64 и mipsel_24kc (MT7621, с r27) на OpenWrt 25.12 и 24.10.
- Стендовые сборки выходят как pre-release `bench-v<версия>-<коммит>` на странице Releases.
- Сообщить о проблеме или новом модеме — формы в Issues. Отчёт `medvemodem diag profile` не содержит IMEI, ICCID,
  номеров и текстов SMS.

## Лицензия и происхождение

GPL-3.0-only ([LICENSE](LICENSE)); `medvemodem-lpac` упаковывает lpac под его лицензиями.

MedveModem — независимая реализация: чужой код не копировался, другие проекты изучались только по поведению.
Часть данных APN взята из открытого проекта под GPL-3.0 — см. [`profiles/apn/NOTICE`](profiles/apn/NOTICE).
QModem (MPL-2.0) используется как установленный компонент, не копируется.

## Спасибо сообществу

MedveModem вырос на опыте тех, кто годами возится с модемами на OpenWrt, и мы благодарны каждому:
[luci-app-5gmodem](https://github.com/fildunsky/luci-app-5gmodem) Fildunsky — за открытые заметки о сотнях
модемов и полевых отказах; [QModem](https://github.com/FUjr/QModem) — за менеджер, с которым MedveModem умеет жить
рядом; ROOter — за многолетнюю базу скриптов; Routerich и automodem — за пример того, как сделать модем на роутере
простым для людей; участникам 4PDA и Telegram-чатов — за логи, lsusb и терпение; и тестерам MedveModem — за отчёты,
без которых половина исправлений не случилась бы. Весь этот багаж знаний изучался, систематизировался, код не копировался; подробности — в
[зоопарке модемов](docs/modem-zoo/README.md).

---

## In English

MedveModem is a profile-driven modem manager for OpenWrt 24.10 and 25.12. For every modem it picks one owner —
ModemManager, QModem or its own native path (QMI, MBIM, AT dial through netifd) — keeps the others off the device,
watches the connection and recovers what breaks without touching a working channel. It comes with a LuCI app, a
console (CLI and TUI) and an optional Telegram bot. Bench builds are published as `bench-v*` pre-releases; the
changelogs are available in [Russian](docs/CHANGELOG.md) and [English](docs/CHANGELOG.en.md). The LuCI app is in English and Russian (LuCI's
language picks one), the bot in Russian or English (its own setting), the console and the system log in English;
the main manuals and guides are available in English and Russian via the [documentation index](docs/README.md). The English changelog covers the same 251 versioned entries as the Russian original; some older descriptions are condensed. The Telegram bot has a full [English guide](packages/medvemodem-bot/README.en.md).
GPL-3.0-only; an independent implementation, no code copied from the projects studied.

![MedveModem diagram: the front ends (LuCI, console, Telegram bot) talk to the medvemodemd engine over ubus; each modem has exactly one executor — ModemManager, QModem, MedveModem itself or the modem's web](docs/img/architecture-en.svg)

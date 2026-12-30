# Модемный зоопарк · AT-команды

[← Модемный зоопарк](README.md) · **Русский** · [English](AT-COMMANDS.en.md)

**Присутствие команды в справочнике не означает, что её можно выполнять.** Здесь собраны запросы, команды изменения настроек и опасные операции, включая зависящие от прошивки.

Дополнительные шаблоны приведены в [справочнике команд QModem и других проектов](AT-REFERENCE.md).

## Обозначения риска

- **READ** — запрос данных, диагностика или запрос проверочного значения.
- **MUTATING** — меняет состояние модема, сеанса или радиомодуля.
- **EXPERIMENTAL** — данных мало или подтверждение только косвенное.
- **HIGH** — запись постоянных настроек, повторное обнаружение устройства, сброс или переход в загрузчик.
- **DESTRUCTIVE** — операции с EFS, NV или интерфейсами, после которых сложно восстановить устройство.
- **UNSUPPORTED OBSERVED** — модем может объявлять о поддержке команды, хотя на практике услуга недоступна.

## Foxconn T99W640 / Dell DW5934e / SDX72 · Результаты исследования

**Команды отличаются от SDX55.** В исследовании владельца (версия 2.4 от 18.11.2026) запросы чтения проверяли на инженерной прошивке ENG. Для серийной Retail изучали только код. См. [AT, 34 подкоманды ftm и диагностику QCDM/NV/EFS](modems/foxconn-t99w640-at-diag.md). **В экспериментальном профиле USB MBIM под управлением ModemManager эти команды не используются для фонового опроса или записи.**

| Команда | Тип | Риск и ограничения прошивки |
| --- | --- | --- |
| `AT+TEMP?`, `AT$QCTEMP` | telemetry | **READ** На ENG доступны четыре термодатчика AP и датчик CP. |
| `AT+CA_INFO?` | radio.ca | **READ** На ENG показывает диапазоны и ширину полосы PCC и SCC в МГц. |
| `AT$QCSQ`, `AT$QCRSRP`, `AT$QCRSRQ` | radio.signal | **READ** На ENG показывает сигнал обслуживающей соты и RSRP/RSRQ по приёмным цепям. Варианты VZW вызывают сбой. |
| `AT+RSSI=LTE,ALL` | radio.signal | **READ-LIKE** Запрос по антенне с параметрами. На `AT+RSSI?` модем отвечает ошибкой аргумента. |
| `AT+LTE_LOCK?` | cell.lock | **READ** На ENG показывает текущую привязку к соте LTE. |
| `AT+LTE_LOCK=<PCI>,<EARFCN>` | cell.lock | **MUTATING / UNTESTED** Запись до восьми пар. Первым указывают PCI. Функция отключена. |
| `AT+LTE_LOCK` без параметров | cell.lock | **MUTATING** Снимает привязку. Это команда изменения. |
| `AT+NR5G_LOCK?` | cell.lock | **READ** На ENG. Формат записи NR — `band,scs,dl_arfcn,pci_count,pci...`. Запись отключена. |
| `AT+SLMODE?` | radio.mode | **READ** На ENG при записи указывают срок действия и код режима 0–7. Маска SDX55 здесь неприменима. |
| `AT+SLBAND?`, `AT+BAND_PREF?` | radio.band | **READ** На ENG запись `SLBAND` различает отключение (1) и включение (2). |
| `AT+CA_ENABLE?` | radio.ca | **READ** При записи **0 включает агрегацию**, значения 1–255 отключают её. |
| `AT+FCC_LOCK?` | security | **READ** В конце ответа может отсутствовать `OK`. Внутренний флаг не подтверждает авторизацию FCC по QMI со стороны роутера. |
| `AT+ODIS?` | OEM | **READ** Команда `AT+ODIS` без параметров **сбрасывает настройки профиля**. |
| `AT+VZWRSRP?`, `AT+VZWRSRQ?` | radio.signal | **KNOWN CRASH** На проверенной ENG вызывает аварийный перезапуск CP (MHI SSR). Не запрашивать. |
| `AT+ULCA`, `AT+DPR=rm_all` | CA / SAR | **MUTATING / DESTRUCTIVE** Опасно даже без обычного синтаксиса записи. |
| `ftm check_...` | factory | **REFERENCE ONLY** 34 подкоманды через фирменную команду QMI 0x555D вне обычного AT-канала. Заводской доступ отключён. |
| QCDM / DIAG | diagnostic | **REFERENCE ONLY** Отдельный двоичный канал HDLC. Фоновый опрос, запись NV/EFS и активация отключены. |

## Команды Foxconn T99W175 / SDX55

| Команда | Категория | Риск | Назначение | Источник |
|---|---|---|---|---|
| `AT^TEMP?` | telemetry | **READ** | Температуры TSENS, PA и корпуса (Skin). | Отчёт о профилях USB T99W175 |
| `AT^DEBUG?` | telemetry | **READ** | Диагностика основной и дополнительных сот LTE/NR, сигнала и агрегации. | Отчёт о профилях USB T99W175 |
| `AT+CGMI` | identity | **READ** | Производитель. | Профили из отчёта |
| `AT+CGMM` | identity | **READ** | Модель. | Профили из отчёта |
| `AT+CGMR` | identity | **READ** | Версия прошивки. | Профили из отчёта |
| `AT+CGSN` | identity | **READ** | IMEI. | Профили из отчёта |
| `AT+CIMI` | sim | **READ** | IMSI. | Профили из отчёта |
| `AT+ICCID` | sim | **READ** | ICCID. | Профили из отчёта |
| `AT^BAND_PREF?` | radio.band | **READ** | Включённые и отключённые диапазоны WCDMA, LTE и NR5G. | Отчёт, _qualcomm_sdx55_common |
| `AT^BAND_PREF` | radio.band | **MUTATING** | Сброс масок диапазонов всех технологий к исходным значениям. Опасно выполнять в качестве скрытого подготовительного шага. | Отчёт, _qualcomm_sdx55_common |
| `AT^BAND_PREF=LTE,2,<bands>` | radio.band | **MUTATING** | Замена набора разрешённых диапазонов LTE. | Отчёт, _qualcomm_sdx55_common |
| `AT^BAND_PREF=WCDMA,2,<bands>` | radio.band | **MUTATING** | Замена набора разрешённых диапазонов WCDMA. | Отчёт, _qualcomm_sdx55_common |
| `AT^BAND_PREF=NR5G,2,<bands>` | radio.band | **MUTATING** | Замена набора разрешённых диапазонов NR5G. | Отчёт, _qualcomm_sdx55_common |
| `AT^SLMODE?` | radio.mode | **READ** | Текущий режим радиодоступа. | Отчёт, _qualcomm_sdx55_common |
| `AT^SLMODE=1,<mask>` | radio.mode | **MUTATING** | Маска технологий T99W175. Биты 1, 2 и 4 соответствуют WCDMA, LTE и NR5G. | Отчёт, _qualcomm_sdx55_common |
| `AT^LTE_LOCK?` | cell.lock | **READ** | Текущая привязка к соте LTE. | Отчёт, _qualcomm_sdx55_common |
| `AT^LTE_LOCK=<PCI>,<EARFCN>` | cell.lock | **MUTATING** | Привязка к соте LTE. Сначала PCI, затем EARFCN. Изменение вступает в силу после перезапуска модема. | Отчёт, _qualcomm_sdx55_common |
| `AT^LTE_LOCK` | cell.lock | **MUTATING** | Снятие привязки LTE. | Отчёт, _qualcomm_sdx55_common |
| `AT^WCDMA_LOCK?` | cell.lock | **READ** | Состояние привязки WCDMA. | Отчёт, _qualcomm_sdx55_common |
| `AT^WCDMA_LOCK` | cell.lock | **MUTATING** | Снятие привязки WCDMA. | Отчёт, _qualcomm_sdx55_common |
| `AT^NR5G_LOCK?` | cell.lock | **READ** | Состояние привязки NR5G. | Отчёт, _qualcomm_sdx55_common |
| `AT^NR5G_LOCK=<PCI>,<NR-ARFCN>` | cell.lock | **EXPERIMENTAL** | В другом менеджере предложен синтаксис по аналогии с LTE. Там прямо указано, что реального журнала обмена с форума нет. Запись не проверена. | Отчёт, _qualcomm_sdx55_common |
| `AT^NR5G_LOCK` | cell.lock | **MUTATING** | Снятие привязки NR5G. | Отчёт, _qualcomm_sdx55_common |
| `AT^CA_ENABLE?` | radio.ca | **READ** | Флаг включения агрегации. | Отчёт, _qualcomm_sdx55_common |
| `AT+CFUN=1,1` | reset | **MUTATING** | Перезапуск модема. Нужен также после некоторых изменений привязки к соте. | Отчёт и сторонние скрипты |
| `AT^CUSTOMER?` | firmware.personality | **READ** | Текущий профиль заказчика (CUSTOMER). | Материалы 4PDA по T99W175 |
| `AT^CUSTOMER=<n>` | firmware.personality | **HIGH** | Смена профиля OEM. Могут измениться VID:PID, доступные наборы интерфейсов и поведение прошивки. | Материалы 4PDA по T99W175 |
| `AT+USBSWITCH=00B3` | transport.composition | **HIGH** | Выбор MBIM для описанных сочетаний прошивки и профиля заказчика. | Материалы 4PDA по T99W175 |
| `AT+USBSWITCH=00B7` | transport.composition | **HIGH** | Выбор QMI/RMNET для описанных сочетаний прошивки и профиля заказчика. | Материалы 4PDA по T99W175 |
| `AT+USBSWITCH=9025` | transport.composition | **HIGH** | Выбор Qualcomm QMI/RMNET с DIAG, ADB, MODEM и NMEA на указанной прошивке. | Материалы 4PDA по T99W175 |
| `AT+USBSWITCH=90D5` | transport.composition | **HIGH** | Выбор Qualcomm MBIM на указанной прошивке. | Материалы 4PDA по T99W175 |
| `AT^SETCONFIG=0` | transport.composition | **HIGH** | По данным сообщества, выбирает MBIM на более новых прошивках. | Материалы 4PDA по T99W175 |
| `AT^SETCONFIG=1` | transport.composition | **HIGH** | По данным сообщества, выбирает QMI на более новых прошивках. | Материалы 4PDA по T99W175 |
| `AT^EFS="/policyman/carrier_policy.xml",0` | efs.policy | **DESTRUCTIVE** | Удаление файла правил оператора. Для восстановления может понадобиться перепрошивка. | Сторонние скрипты, наблюдения по t99w175 и 4PDA |
| `AT^EFS="/policyman/policies.xml",0` | efs.policy | **DESTRUCTIVE** | Удаление policies.xml при наличии файла. | Сторонние скрипты, наблюдения по t99w175 и 4PDA |
| `AT^EFS="/policyman/lte_feature_restrictions.xml",0` | efs.policy | **DESTRUCTIVE** | Удаление правил ограничения функций LTE. | Опыт пользователей T99W175 на 4PDA |
| `AT^EFS="/policyman/us_fcc_band_restrictions.xml",0` | efs.policy | **DESTRUCTIVE** | Удаление ограничений FCC на диапазоны. | Опыт пользователей T99W175 на 4PDA |
| `AT^EFS="/nv/item_files/modem/lte/rrc/lte_feature_ca.xml",0` | efs.radio | **DESTRUCTIVE** | Удаление файла функций агрегации LTE. | Опыт пользователей T99W175 на 4PDA |
| `AT^EFS="/nv/item_files/modem/lte/rrc/PC2_WHITELIST.xml",0` | efs.radio | **DESTRUCTIVE** | Удаление списка разрешений PC2. | Опыт пользователей T99W175 на 4PDA |
| `AT^EFS="/nv/item_files/modem/lte/rrc/PC2_WHITELIST.xml_Subscription01",0` | efs.radio | **DESTRUCTIVE** | Удаление списка разрешений PC2 для отдельной подписки. | Опыт пользователей T99W175 на 4PDA |
| `AT^EFS="/nv/item_files/modem/lte/rrc/cap/disable_gap_less_meas",0` | efs.radio | **DESTRUCTIVE** | Удаление параметра запрета измерений без пауз. | Опыт пользователей T99W175 на 4PDA |
| `AT^EFS="/nv/item_files/modem/lte/common/ca_disable",0` | efs.radio | **DESTRUCTIVE** | Удаление параметра запрета агрегации. | Опыт пользователей T99W175 на 4PDA |
| `AT^EFS="/nv/item_files/modem/lte/rrc/efs/lte_feature_enable"` | efs.radio | **READ** | Чтение параметра включения функций LTE. | Опыт пользователей T99W175 на 4PDA |
| `AT^EFS="/nv/item_files/modem/lte/rrc/efs/lte_feature_enable_Subscription01"` | efs.radio | **READ** | Чтение параметра включения функций LTE для отдельной подписки. | Опыт пользователей T99W175 на 4PDA |
| `AT^EFS="/nv/item_files/modem/lte/rrc/efs/lte_feature_enable",32,"FF,..."` | efs.radio | **DESTRUCTIVE** | Перезапись 32 байт настроек функций LTE значениями FF. Последствия зависят от прошивки. | Опыт пользователей T99W175 на 4PDA |
| `AT^EFS="/nv/item_files/modem/lte/rrc/efs/lte_feature_enable_Subscription01",32,"FF,..."` | efs.radio | **DESTRUCTIVE** | Перезапись настроек функций для отдельной подписки. | Опыт пользователей T99W175 на 4PDA |
| `AT^SBFS=0` | firmware | **HIGH** | Команда из набора исправлений сообщества. По сообщениям пользователей, на некоторых прошивках перезапускает модем. | Опыт пользователей T99W175 на 4PDA |
| `AT+FOTA_SWITCH=0` | firmware | **HIGH** | Команда из набора исправлений сообщества, влияющая на обновление по воздуху (FOTA). | Опыт пользователей T99W175 на 4PDA |

### Подключение и особенности работы

- Для 1e2d:00b3 указан MBIM, для 1e2d:00b7 — QMI/RMNET.
- Для 05c6:90d5 указан MBIM, для 05c6:9025 — QMI/RMNET.
- В таблицах сообщества 00b8 и 00b9 соответствуют дополнительным вариантам MBIM и QMI. Доступность зависит от прошивки и профиля заказчика.
- В описанных профилях способ подключения определяют по привязанному драйверу (qmi_wwan, cdc_mbim или cdc_ether). Одного PID недостаточно.
- QMI поверх MBIM — отдельный способ управления. Если узел WDM обслуживает cdc_mbim, qmicli использует --device-open-mbim. Так получают доступ к дополнительным функциям QMI и eSIM. ModemManager использует тот же механизм для разблокировки FCC на Foxconn.
- В modeminfo прямой QMI и QMI поверх MBIM — разные режимы qmi_trap. В другом менеджере телеметрия modeminfo/QMI настраивается независимо от сетевого протокола. В документации важно различать оба канала.
- В диагностике из Telegram для 05c6:9025 с F0.6.0.0.6.GC.004 видны cdc-wdm0, ttyUSB0..3, qmi_wwan и подключённый модем в ModemManager.
- В стороннем проекте SMS работали примерно на десяти T99W175 в режиме 00B7. На других прошивках и при ином составе интерфейсов AT-порты могут не отвечать. Их доступность проверяют отдельно.
- Конфликт qmi-proto с ModemManager за управление сетью отличается от согласованной работы qmicli, MM и COM-портов. Доступ распределяют по ресурсам и операциям.
- Для eSIM на SDX55 (T99W175 / MV31-W) lpac выбирает канал APDU по драйверу cdc-wdm. Для qmi_wwan используется QMI, для cdc_mbim — MBIM. ModemManager тоже может работать с qmi_wwan.
- При открытии eUICC по MBIM возможен переход с рабочей SIM на пустой слот eSIM с потерей связи. Важно сохранить LPAC_APDU_MBIM_SKIP_SLOT_MAPPING=1 и восстановить прежнее соответствие слотов.
- На SDX55 передача длинных APDU иногда срывает загрузку профиля. Пользователям приходилось повторять попытки. После сбоя возможна ошибка euicc_init -1 вплоть до переключения слота SIM. Ответ iccid_already_exists при повторе означает, что предыдущая установка состоялась.
- После активации профиля SDX55 может продолжать использовать старый до AT+CFUN=1,1, если прошивка не обрабатывает REFRESH.

## Команды Foxconn T77W968 / Dell DW5821e

| Команда | Категория | Риск | Назначение | Источник |
|---|---|---|---|---|
| `AT+TEMP` | telemetry | **READ** | Температура на прошивках с поддержкой +TEMP. | Профиль 413c81d7 из отчёта |
| `AT^TEMP?` | telemetry | **READ** | Показания датчиков PA, TSENS и XO. | Профиль 413c81d7 из отчёта |
| `AT^CA_INFO?;^DEBUG?` | telemetry | **READ** | Диагностика агрегации, основной и дополнительных сот. | Профиль 413c81d7 из отчёта |
| `AT^VERSION?` | identity | **READ** | Полная версия прошивки. | Профиль 413c81d7 из отчёта |
| `ATI` | identity | **READ** | Запасной способ узнать модель и версию. | Профиль 413c81d7 из отчёта |
| `AT+GSN` | identity | **READ** | IMEI. | Профиль 413c81d7 из отчёта |
| `AT+CIMI` | sim | **READ** | IMSI. | Профиль 413c81d7 из отчёта |
| `AT+ICCID` | sim | **READ** | ICCID. | Профиль 413c81d7 из отчёта |
| `AT^SLMODE?` | radio.mode | **READ** | Режим радиодоступа. Коды T77W968 отличаются от SDX55/T99W175. | Отчёт, _foxconn_t77w968 |
| `AT^SLMODE=1,4` | radio.mode | **MUTATING** | Автоматический выбор на T77W968. | Отчёт, _foxconn_t77w968 |
| `AT^SLMODE=1,14` | radio.mode | **MUTATING** | Только WCDMA на T77W968. | Отчёт, _foxconn_t77w968 |
| `AT^SLMODE=1,30` | radio.mode | **MUTATING** | Только LTE на T77W968. | Отчёт, _foxconn_t77w968 |
| `AT^SLMODE=1,35` | radio.mode | **MUTATING** | WCDMA и LTE на T77W968. | Отчёт, _foxconn_t77w968 |
| `AT^SLBAND=?` | radio.band | **READ** | Диапазоны LTE, которые поддерживает текущая прошивка. | Отчёт, _foxconn_t77w968 |
| `AT^SLBAND?` | radio.band | **READ** | Включённые и отключённые диапазоны WCDMA и LTE. | Отчёт, _foxconn_common1 |
| `AT^SLBAND=LTE,2,<bands>` | radio.band | **MUTATING** | Замена набора разрешённых диапазонов LTE. | Отчёт, _foxconn_common1 |
| `AT^ULCA?` | radio.ulca | **READ** | Состояние агрегации на передачу (ULCA). | Отчёт, _foxconn_t77w968 |
| `AT^ULCA` | radio.ulca | **MUTATING** | Включение ULCA. Надёжной команды отключения в источниках нет. | Отчёт, _foxconn_t77w968 |
| `AT^GETLTECAT?` | radio.capability | **READ** | Категория LTE. Для T77W968 в профиле указана Cat.16. | Примечания к _foxconn_t77w968 |
| `AT^MCFG?` | firmware.profile | **READ** | Текущий профиль оператора или заказчика на T77W968 с F1.0.0.5.2. | Отчёт из Telegram о прошивке роутера |
| `AT^MCFG=?` | firmware.profile | **READ** | Список доступных профилей перед выбором. Номер GC зависит от прошивки. | Отчёт из Telegram о прошивке роутера |
| `AT^MCFG=<profile>` | firmware.profile | **HIGH** | Выбор профиля оператора или прошивки. Идентификатор берут с конкретной версии устройства. Подставлять номер из примера для всех нельзя. | Отчёт из Telegram о прошивке роутера |
| `AT^SBFS=0` | firmware.policy | **HIGH** | На T77/T99 применялось для запрета смены правил или профиля по SIM. Действие зависит от прошивки. | Примеры из Telegram для прошивки роутера |

### Подключение и особенности работы

- В QModem для T77W968 указаны QMI и MBIM.
- В изученном профиле T77W968 драйверы qmi_wwan, cdc_mbim и cdc_ether определяются по текущим интерфейсам USB.
- В другом менеджере Dell 413c:81d7 / 413c:81e0 и Foxconn 0489:e0b4/e0b5 относятся к одному семейству команд T77W968.
- Некоторым модификациям Dell/Foxconn нужна авторизация FCC. При запуске через ModemManager или напрямую по QMI учитывать, кто управляет устройством.
- Числовые значения AT^SLMODE на T77W968 несовместимы с масками T99W175 SDX55. Подстановка чужих значений может незаметно изменить технологию связи.
- В журнале загрузки 413c:81d7 при переходе cdc_mbim → qmi_wwan узлы cdc-wdm0/wwan0 и ttyUSB0..3 исчезли и появились вновь. Фактический драйвер важнее предполагаемой связи CUSTOMER и SETMODE.
- В Telegram для F1.0.0.5.2 описана замена активного RFNV 00028874 штатными файлами для двух или четырёх антенн. Операция опасна и относится к сервисному восстановлению. Калибровочные файлы здесь не хранятся.

## Команды Quectel RM500/RM502/RM520/RG520 на Qualcomm 5G

| Команда | Категория | Риск | Назначение | Источник |
|---|---|---|---|---|
| `AT+QENG="servingcell"` | cell.telemetry | **READ** | Обслуживающая сота LTE/NR, регистрация и сигнал. | Отчёт и QModem |
| `AT+QENG="neighbourcell"` | cell.telemetry | **READ** | Соседние соты. Формат ответа зависит от поколения и прошивки. | Отчёт и QModem |
| `AT+QCAINFO` | radio.ca | **READ** | Агрегация PCC/SCC, диапазоны и каналы. | Отчёт и QModem |
| `AT+QRSRP` | radio.signal | **READ** | RSRP по приёмным цепям при наличии поддержки. | Шаблоны Quectel из отчёта |
| `AT+QNWINFO` | radio.serving | **READ** | Текущая технология, оператор, диапазон и канал. | Отчёт и QModem |
| `AT+QTEMP` | hardware.temperature | **READ** | Показания термодатчиков. | Отчёт и QModem |
| `AT+QCFG="usbnet"` | transport.composition | **READ** | Текущий сетевой режим USB. | Отчёт и QModem |
| `AT+QCFG="usbnet",<mode>` | transport.composition | **HIGH** | Смена режима USB. При повторном обнаружении могут измениться интерфейсы управления и передачи данных. | QModem и оценка риска из отчёта |
| `AT+QCFG="usbcfg",...` | transport.composition | **HIGH** | Изменение набора функций USB. При ошибке роутер может потерять доступ к нужным портам. | Отчёт, DANGEROUS_AT |
| `AT+QCFG="data_interface",...` | transport.composition | **HIGH** | Выбор интерфейса данных для USB или PCIe. | Отчёт, DANGEROUS_AT |
| `AT+QCFG="pcie/mode",...` | transport.pcie | **HIGH** | Смена режима PCIe может сделать модем недоступным через текущее подключение. | Отчёт, DANGEROUS_AT |
| `AT+QPCIE="adb",1` | transport.pcie | **DESTRUCTIVE** | На RM520N с PCIe сообщали о стойком отключении всех портов USB. Для восстановления понадобились EDL и перепрошивка. | Отчёт об опасных операциях |
| `AT+QFASTBOOT` | bootloader | **HIGH** | Переход в загрузчик fastboot. Роутер может потерять модем до восстановления или перезапуска. | Отчёт, DANGEROUS_AT |
| `AT+QPRTPARA=3` | nv.parameters | **DESTRUCTIVE** | Сброс параметров. Опасная операция приведена для справки. | Отчёт, DANGEROUS_AT |
| `AT+QNWPREFCFG="mode_pref"` | radio.mode | **READ** | Приоритет технологий связи на моделях Quectel с 5G. | QModem и отчёт |
| `AT+QNWPREFCFG="mode_pref",<mode>` | radio.mode | **MUTATING** | Настройка приоритета технологий связи. | QModem и отчёт |
| `AT+QNWPREFCFG="<band-item>"` | radio.band | **READ** | Чтение предпочтительных диапазонов LTE/NR для данного семейства прошивок. | QModem |
| `AT+QNWPREFCFG="<band-item>",<mask>` | radio.band | **MUTATING** | Изменение маски предпочтительных диапазонов LTE/NR. | QModem |
| `AT+QNWLOCK="<type>"` | cell.lock | **READ** | Проверка выбранного типа привязки к соте Quectel. | QModem и отчёт |
| `AT+QNWLOCK="<type>",<args>` | cell.lock | **MUTATING** | Привязка к соте. Параметры зависят от поколения и технологии связи. | QModem и отчёт |
| `AT+QNWLOCK="<type>",0` | cell.lock | **MUTATING** | Снятие соответствующей привязки к соте. | QModem |
| `AT+QUIMSLOT?` | sim.switch | **READ** | Активный слот SIM при поддержке управления слотами Quectel. | QModem и отчёт |
| `AT+QUIMSLOT=<slot>` | sim.switch | **MUTATING** | Переключение SIM. Поддержка зависит от модели и прошивки. | QModem |
| `AT+QMBNCFG="List"` | carrier.mbn | **READ** | Список профилей MBN оператора. | Шаблоны Quectel из отчёта |
| `AT+CNMI=2,1,0,0,0` | sms.urc | **MUTATING** | Включение уведомлений +CMTI о SMS. По данным QModem для RM520N-GL, после перезапуска настройку повторяют. | Запись QModem для RM520N-GL |
| `AT+CFUN=1,1` | reset | **MUTATING** | Перезапуск модема после некоторых изменений постоянных настроек. | Практика Quectel и исходные профили |

### Подключение и особенности работы

- В QModem для RM520N с USB указаны QMI, GobiNet, ECM, MBIM, RNDIS и NCM. Для PCIe — QMI, GobiNet и MBIM.
- В профиле RM520N-GLAP PCIe/MHI используются радиокоманды USB-версии RM520N. Меняется только порт управления — /dev/wwan<N>at<M>.
- По данным QModem, на RM520N-GL привязка к соте сбрасывается при перезагрузке.
- Для RM520N-GL в QModem указаны уведомления +CMTI после AT+CNMI=2,1,0,0,0. После перезагрузки настройку повторяют.
- Команды изменения интерфейсов и PCIe приведены для справки. До записи определите модель, прошивку и используемую шину.
- По данным поддержки Quectel, RM520NGLAP-M20-SGASA работает только по PCIe, а серия RM520NGLAA поддерживает USB и PCIe. Названия RM520N-GL недостаточно для проверки совместимости с USB.
- По данным Quectel, QNWLOCK common/5g не поддерживает привязку NSA. Производитель рекомендует QNWLOCK только для испытаний.
- В примечаниях к RM520NGLAAR01A07M4G на форуме Quectel указаны ограничения обычной регистрации в RUS/IRN и предупреждение об откате. Это относится к конкретной прошивке.

## Команды Quectel EC25 / EG25 / EP06 / EM12 LTE

| Команда | Категория | Риск | Назначение | Источник |
|---|---|---|---|---|
| `AT+QENG="servingcell"` | cell.telemetry | **READ** | Обслуживающая сота. Поля ответа различаются у прошивок EC, EP и EM. | Общие профили Quectel из отчёта |
| `AT+QENG="neighbourcell"` | cell.telemetry | **READ** | Поиск соседних сот. | Отчёт и QModem |
| `AT+QCAINFO` | radio.ca | **READ** | Состояние агрегации и составляющие несущие. | Отчёт и QModem |
| `AT+QNWINFO` | radio.serving | **READ** | Технология связи, диапазон, канал и оператор. | Отчёт и QModem |
| `AT+QRSRP` | radio.signal | **READ** | RSRP по цепям LTE при поддержке прошивкой. | Отчёт пользователя |
| `AT+QTEMP` | hardware.temperature | **READ** | Датчики температуры при поддержке прошивкой Quectel. | Отчёт и QModem |
| `AT+QCFG="band"` | radio.band | **READ** | Чтение масок диапазонов ранних моделей Quectel. | Отчёт по EP06/EM12 |
| `AT+QCFG="band",<gw-mask>,<lte-mask>,<td-mask>[,<effect>]` | radio.band | **MUTATING** | Запись масок ранних моделей Quectel. Число и назначение аргументов зависят от прошивки. | Общие профили Quectel из отчёта |
| `AT+QCFG="band",0,<lte-mask>,0,1` | radio.band | **MUTATING** | Вариант замены маски LTE на EM12-G из профиля другого менеджера. | Профиль EM12-G из отчёта |
| `AT+QCFG="nwscanmode"` | radio.mode | **READ** | Чтение режима поиска сети на ранних моделях. | Отчёт и QModem |
| `AT+QCFG="nwscanmode",0` | radio.mode | **MUTATING** | Автовыбор в профиле EP06-E. | Отчёт по EP06-E |
| `AT+QCFG="nwscanmode",2` | radio.mode | **MUTATING** | Только WCDMA в профиле EP06-E. | Отчёт по EP06-E |
| `AT+QCFG="nwscanmode",3` | radio.mode | **MUTATING** | Только LTE в профиле EP06-E. | Отчёт по EP06-E |
| `AT+QCFG="usbnet"` | transport.composition | **READ** | Текущий сетевой режим USB. | Отчёт и QModem |
| `AT+QCFG="usbnet",<mode>` | transport.composition | **HIGH** | Смена сетевого режима USB. Коды зависят от модели и прошивки. | Ограничения QModem и отчёт |
| `AT+QCCID` | sim.iccid | **READ** | ICCID на многих прошивках Quectel LTE. | Общие данные по Quectel |
| `AT+CUSD=1,<code>[,<dcs>]` | ussd | **MUTATING** | Запрос USSD. У EP06-E и EG06-E модем принимал команду, но ответа сети не было. Для EP06-A нужна отдельная проверка. | Особенности из отчёта |
| `AT+CUSD=2` | ussd | **MUTATING** | Завершение сеанса USSD. | Стандартные AT-команды и отчёт о службе USSD |

### Подключение и особенности работы

- В старом скрипте для EP06 2c7c:0306 указаны ttyUSB2 для AT и ttyUSB3 для SMS. Номера портов могут меняться.
- У проверенного EP06-E нет GSM. В nwscanmode 0 означает автовыбор, 2 — WCDMA, 3 — LTE.
- У EM12-G маска LTE длиннее, чем у EP06-E. При записи QCFG=band последним указывается флаг применения.
- У EC25, EP06 и EM12 одноимённые команды могут различаться масками, порядком полей и доступными режимами.
- Отсутствие ответа USSD отмечено именно для модификаций EP06-E и EG06-E.
- В Telegram сообщили об успешном USSD через ModemManager/mmcli на EP06 в режиме QMI без указания модификации. Прямой CUSD на EP06-E/EG06-E ответа не дал. Важны и вариант модема, и способ управления.

## Команды Fibocom FM350 / RW350 на MediaTek

| Команда | Категория | Риск | Назначение | Источник |
|---|---|---|---|---|
| `AT+GTACT?` | radio.mode_band | **READ** | Технология связи, приоритеты и выбранные диапазоны. | Отчёт и QModem |
| `AT+GTACT=?` | radio.capability | **READ** | Допустимые технологии и диапазоны UMTS, LTE и NR. Помогает различить модемы 5G и версии GL-16/RW350 только с 4G при одинаковых идентификаторах. | Отчёт по FM350 |
| `AT+GTACT=<rat>[,<pref1>,<pref2>[,<bands>]]` | radio.mode_band | **MUTATING** | Смена технологии или диапазонов. При сохранении IP-адреса трафик через PDP может остановиться. Требуется переподключение. | Отчёт по FM350 |
| `AT+GTCCINFO?` | cell.telemetry | **READ** | Обслуживающая и соседние соты, несущие семейства FM350. | Отчёт и QModem |
| `AT+GTCAINFO?` | radio.ca | **READ** | Агрегация. Формат `PCC:<band>,<pci>,<earfcn>,<dl_bw>,[<ul_bw>,]<dl_mimo>,...,<rsrp>` и `SCC<n>:<state>,<ul_cfg>,<band>,<pci>,<earfcn>,<dl_bw>,...`. Состояние 2 означает использование. Диапазон кодируется как 100+B (103 = B3), 5000+n или 500+n (5078 = n78). Шаг ширины 200 кГц (50 = 10 МГц). При простое RRC нет PCC. Поле ul_bw зависит от прошивки, первые четыре поля совпадают. С r90 MedveModem читает данные вместе с метриками, в QModem через send_at. | Функции QModem для Fibocom |
| `AT+ECELL` | cell.telemetry | **READ** | Обслуживающая сота. Опережение передачи TA косвенно отражает задержку сигнала, но не даёт точного расстояния. В Alpha 2 при повороте антенны можно отслеживать изменение TA и сигнала. На стенде 16.11.2026 (modems/fibocom-fm350.md) получили технологию, ID соты, TAC, MCC, MNC, PCI, индексы RSRP и RSRQ, их значения с шагом ¼ дБ, TA (при простое пусто), ещё три поля и EARFCN. | Опрос FM350 в modeminfo прошивки роутера, внешний аудит 14.11.2026 |
| `AT+GTPKGVER?` | device.firmware | **READ** | Версия пакета прошивки хранится отдельно от ревизии (AT+CGMR). Для идентификации модема её не используют. Обработчику нужен пример реального ответа FM350. | Опрос FM350 в modeminfo прошивки роутера, внешний аудит 14.11.2026 |
| `AT+ETHERMAL?` | hardware.temperature | **READ** | Показания термодатчиков в шаблоне FM350. | Шаблоны FM350 из отчёта |
| `AT+GTUSBMODE?` | transport.composition | **READ** | Текущий режим USB. На FM350 наблюдали 40 и 41. | Отчёт и QModem |
| `AT+GTUSBMODE=<mode>` | transport.composition | **HIGH** | Смена набора интерфейсов Fibocom. Зависит от поколения и может вызвать повторное обнаружение USB. | Функции QModem для Fibocom |
| `AT+GTDUALSIM?` | sim.switch | **READ** | Активный слот SIM на проверенном FM350. | Отчёт и QModem |
| `AT+GTDUALSIM=<slot>` | sim.switch | **MUTATING** | Переключение слота SIM при наличии поддержки. | QModem и отчёт |
| `AT+SIMTYPE?` | sim.type | **READ** | Различение физической USIM и eSIM на проверенном FM350. | Отчёт, quirks/simslot |
| `AT+ICCID` | sim.iccid | **READ** | Чтение ICCID. | Отчёт и QModem |
| `AT+GTPKGVER?` | identity.firmware | **READ** | Версия пакета прошивки Fibocom. | Шаблоны FM350 из отчёта |
| `AT+CUSD=?` | ussd | **READ** | На проверенном FM350 прошивка объявляет поддержку CUSD. Работу дополнительных услуг это не гарантирует. | Испытания пользователя |
| `AT+CUSD=1,<code>[,<dcs>]` | ussd | **UNSUPPORTED OBSERVED** | На 0e8d:7126/7127 многочисленные проверки не дали полезного ответа. Команда приведена для описания сбоя. | Особенности из отчёта |
| `AT+GTFCCLOCKGEN` | radio.fcc | **READ** | Запрос проверочного значения для разблокировки FCC в стороннем скрипте Fibocom (режим hostless). | Сторонний скрипт create_hostless.sh |
| `AT+GTFCCLOCKVER=<response>` | radio.fcc | **MUTATING** | Отправка рассчитанного ответа FCC. Скрипт считает +GTFCCLOCKVER: 1 признаком успеха. | Сторонний скрипт create_hostless.sh |
| `AT+GTRXPATHEN=<rat>,<mask>` | radio.antenna-path | **EXPERIMENTAL** | Выбор приёмных цепей FM350 для проверки антенн. В примере из Telegram используются маски 1, 2, 4 и 8. Обязательно вернуть 15 (все цепи). | Вложение Telegram fm350_antenna_scan.sh |
| `AT+CESQ` | radio.signal | **READ** | Расширенные данные сигнала для HSPA и диагностики цепей FM350. В примере сообщества RSCP и EcNo рассчитываются из полей CESQ. | Вложения Telegram с обработчиком и проверкой антенн |
| `AT+CCHO="A0000005591010FFFFFFFF8900000100"` | sim.euicc | **READ** | Открытие логического канала ISD-R на eUICC. FM350-GL возвращает только номер («1») без +CCHO:. Команду принимает один порт tty, номер которого может меняться. Другие отвечают на AT, но игнорируют CCHO. После проверки закрыть открытый канал. | Отчёт, esim.sh / esim-apdu-bridge.sh (v3.2.2) |
| `AT+CGLA=<channel>,<length>,"<apdu>"` | sim.euicc | **MUTATING** | Передача одной APDU по открытому каналу. Параметр `<length>` задаёт число шестнадцатеричных символов (27.007). На длину в байтах FM350 не отвечает. Пустой ответ указывает на потерю обмена, например при занятом порте или повторном обнаружении. | Отчёт, esim.sh / esim-apdu-bridge.sh (v3.2.2) |
| `AT+CCHC=<channel>` | sim.euicc | **MUTATING** | Закрытие логического канала. Их число ограничено. Если прерванная операция оставила канал открытым, CCHO может молчать на всех портах, создавая впечатление отсутствия eSIM. На FM350 закрытие каналов 1–4 восстановило связь без отключения питания. | Отчёт, esim.sh / esim-apdu-bridge.sh (v3.2.2) |
| `AT+GTESIMCFG=0,0,0` | sim.euicc | **HIGH** | В меню QModem для Fibocom указано «Unlock ESIM». Действие и сохранение результата не описаны. До проверки документации или устройства — только для справки. | QModem at_commands_en.json |

### Подключение и особенности работы

- По данным QModem, USB-версии FM350/FM350R используют RNDIS, версии PCIe — MBIM. В профиле нужно указывать шину.
- В отчёте по USB 0e8d:7126/7127 отмечены только GTUSBMODE 40 и 41, оба с RNDIS. В netifd используется отдельный протокол fibocom.
- После смены диапазонов через GTACT сетевые настройки могут сохраниться при полной остановке трафика. В таком случае требуется переподключить интерфейс, даже если AT-команда вернула успех.
- На 0e8d:7127 подтверждена eUICC. Для выбора слота и определения типа карты используются GTDUALSIM и SIMTYPE.
- На проверенных прошивках 7126/7127 USSD не заработал даже при смене кодировки, технологии связи и порта.
- В старых скриптах 0e8d:7126/7127 обслуживаются как hostless/ECM со смещениями портов 1/3 и проверкой FCC. В QModem и отчёте USB-интерфейсы определены как RNDIS. Термины относятся к разным источникам.
- В Telegram для одной тестовой прошивки роутера указаны GTUSBMODE 40/41 и соответствующие 0e8d:7127/7126. Управление, AT и SMS делили один порт ACM. Доступ нужно согласовывать, а номера tty определять заново.
- В примере сообщества проверка антенн меняет GTRXPATHEN и при выходе возвращает маску 15. Это ручная диагностика для специалистов. В фоновый опрос её включать нельзя.
- На FM350-GL встроенный AT-драйвер lpac 2.3.0 зависал на es10b_prepare_download ровно через 240 с. Буфер at_expect терял синхронизацию в длинных цепочках CGLA. Загрузку удалось завершить с LPAC_APDU=stdio и мостом для коротких обменов CCHO/CGLA/CCHC.
- В lpac 2.3.0 драйвер stdio для APDU сообщает об ошибке до чтения ответа. Исправление 977c324 вышло 02.11.2025 после релиза. Мосту нужен lpac 2.2.x или сборка с исправлением.
- В режиме USB fibocom/RNDIS у FM350 отсутствует cdc-wdm, поэтому eUICC доступна только через AT. Для PCIe в QModem указан MBIM. Доступ к eUICC через него ещё не проверяли.
- При пустой eUICC протокол fibocom повторяет регистрацию примерно раз в 70 с и занимает AT-порт, мешая загрузке профиля. На время операции подключение приостанавливают. Доступ к SM-DP+ должен сохраниться через другой канал.
- FM350 медленно выполняет Store-Data на eUICC. Загрузка профиля может занять до 10 минут.
- После включения профиля FM350 самостоятельно выполняет REFRESH по SGP.22. Сброс CFUN, необходимый для T99W175 на SDX55, здесь не требуется.
- При смене слота SIM модем определяется заново. FM350 разрешает все диапазоны, поэтому сохранённую маску и APN применяют повторно.
- С eUICC встречаются 0e8d:7127 (проверено на устройстве) и 0e8d:7126.

## Команды Fibocom L850 / L860 на Intel XMM

| Команда | Категория | Риск | Назначение | Источник |
|---|---|---|---|---|
| `AT+XACT?` | radio.mode_band | **READ** | Технология связи, приоритеты и диапазоны XMM. | Профили XMM из отчёта |
| `AT+XACT=?` | radio.capability | **READ** | Доступные режимы и диапазоны XMM. | Шаблоны XMM из отчёта |
| `AT+XACT=<rat>,<pref1>,<pref2>,<bands>` | radio.mode_band | **MUTATING** | Изменение технологии и диапазонов. Профиль сохраняет последнюю часть списка диапазонов, поскольку короткая запись способна сбросить выбор. | Отчёт по L850/L860 |
| `AT+XLEC?` | radio.ca | **READ** | Агрегация LTE и составляющие несущие. | Отчёт по XMM |
| `AT+XMCI=1` | cell.telemetry | **MUTATING** | Включение или запрос информации о сотах XMM. На некоторых системах меняет порядок выдачи данных, поэтому выполняется отдельно от пассивного опроса. | Опыт управления XMM на прошивке роутера |
| `AT+RSRP?` | radio.signal | **READ** | RSRP по приёмным цепям. | Шаблоны XMM из отчёта |
| `AT+RSRQ?` | radio.signal | **READ** | RSRQ по приёмным цепям. | Шаблоны XMM из отчёта |
| `AT+XCCINFO?` | cell.telemetry | **READ** | Сведения о сотах XMM при поддержке прошивкой. | Профили XMM из отчёта |
| `at@errc:pcell_scell_measurement_info()` | radio.diagnostic | **READ** | Инженерные измерения Intel по основной и дополнительным сотам и антенным цепям. | Шаблоны XMM из отчёта |
| `at@nvm:cal_usbmode.num?` | transport.composition | **READ** | Чтение настройки USB из NVM на XMM. | Отчёт по XMM |
| `AT+GTUSBMODE=0` | transport.composition | **HIGH** | Старый способ смены режима Fibocom. На L860 с прошивками 18600/18601 возможен отказ. | Отчёт, modemswitch |
| `at@nvm:cal_usbmode.num=0` | transport.composition | **HIGH** | Запись режима USB в NVM на прошивках L860, из которых удалили GTUSBMODE. | Отчёт, modemswitch |
| `at@store_nvm(cal_usbmode)` | nv.parameters | **HIGH** | Сохранение cal_usbmode. Без сохранения режим сбрасывается при перезагрузке. | Отчёт, modemswitch |
| `at@sic:freq_lock(0,3,<band>,1,<earfcn>,<pci>)` | cell.lock | **HIGH** | Привязка LTE к частоте или соте. Доступна только запись. Нужен переход в авиарежим и последующий сброс. | Отчёт по L850/L860 |
| `at@sic:freq_lock(0,3,255,0,4294967295,65535)` | cell.lock | **MUTATING** | Снятие привязки XMM к частоте или соте с помощью специальных значений прошивки. | Отчёт по L850/L860 |
| `AT+CFUN=4` | radio.power | **MUTATING** | Авиарежим перед изменением freq_lock на XMM. | Отчёт по L850/L860 |
| `AT+CFUN=15` | reset | **HIGH** | Полный сброс Intel после freq_lock. Устройство может заново определиться по USB. | Отчёт по L850/L860 |
| `AT+CFUN=1` | reset | **HIGH** | Обычное включение радиомодуля. На L860-GL-16 с 18601 после freq_lock может вызвать бесконечный поиск сети. Порядок завершения зависит от версии. | Отчёт об испытаниях |
| `AT+GTDUALSIM?` | sim.switch | **READ** | Проверка слота SIM на поддерживаемых Fibocom XMM. | Шаблоны из отчёта |
| `AT@nvm:dyn_uta_3.data[2]?` | sms.diagnostic | **READ** | Чтение байта NVM. На прошивке 18500.5001.00.05.27.30 с CustPack 001.035 пользователь связал бит 2 (маска 0x04) с приёмом SMS. При значении 2 сообщения не приходили, при 6 приходили. | Отчёт 4PDA от 13.12.2026 |
| `AT@nvm:dyn_uta_3.data[2]=6` | sms.repair | **HIGH** | Установка бита 2 для восстановления приёма SMS. Без сохранения ниже эффект теряется при отключении питания. Только вручную. | Отчёт 4PDA от 13.12.2026 |
| `AT@store_nvm(dyn_uta_3)` | sms.repair | **HIGH** | Сохранение dyn_uta_3 («Committed to NVM flash... OK»). Значение сохраняется при отключении питания. | Отчёт 4PDA от 13.12.2026 |

### Подключение и особенности работы

- В сторонних скриптах 8087:095a и 2cb7:000b отмечены как XMM. В старых записях для AT указан ttyACM0, для SMS — ttyACM2. Встречался также 2cb7:0007.
- Для L850/L860 в XACT 1 означает 3G, 2 — 4G, 4 — 3G+4G или автовыбор. Диапазоны 3G задаются номером, для LTE к номеру прибавляется 100.
- На L860 с прошивкой 18600/18601 после удаления GTUSBMODE может потребоваться прямая запись cal_usbmode в NVM.
- Привязку к соте можно только записать. Профиль запоминает переданное значение, поскольку прошивка не позволяет его прочитать.
- Завершение через CFUN зависит от прошивки. Для некоторых L860 после freq_lock пользователям помогал CFUN=15.
- В журналах ядра и системы из Telegram для 8087:095a при запуске неоднократно исчезают и возвращаются ttyACM и CDC-NCM. Одно физическое подключение может вызвать несколько событий подключения и настройки.
- В выводе modem-diag видны ttyACM0/1/2 и wwan0/1/2, но активен только wwan0. Число сетевых функций USB не равно числу доступных сеансов.

## Команды Quectel RM551E-GL

| Команда | Категория | Риск | Назначение | Источник |
|---|---|---|---|---|
| `AT+CGMI` | identity | **READ** | Производитель из профиля 2c7c:0122. | Отчёт по профилю RM551E |
| `AT+CGMM` | identity | **READ** | Модель из специального профиля. | Отчёт по профилю RM551E |
| `AT+CGMR` | identity | **READ** | Ревизия прошивки из профиля. Для анализа особенностей важен полный номер сборки. | Отчёт по профилю RM551E |
| `AT+QNWINFO` | radio.serving | **READ** | Технология, оператор, диапазон и канал. | Отчёт по профилю RM551E |
| `AT+QCAINFO` | radio.ca | **READ** | Данные об агрегации несущих. | Отчёт по профилю RM551E |
| `AT+QENG="servingcell"` | cell.telemetry | **READ** | Диагностика обслуживающей соты и радиосвязи. | Отчёт по профилю RM551E |
| `AT+QSPN` | sim.operator | **READ** | Имя оператора при опросе RM551E. | Отчёт по профилю RM551E |
| `AT+QNWPREFCFG="lte_band"` | radio.band | **READ** | Список предпочтительных диапазонов LTE. | Отчёт, _quectel_common2 |
| `AT+QNWPREFCFG="lte_band",<bands>` | radio.band | **MUTATING** | Выбор диапазонов LTE. В отчёте №24 на RM551E настройка применилась сразу. Проверьте результат чтением и запишите версию прошивки. | Отчёт №24 и _quectel_common2 |
| `AT+QNWPREFCFG="nsa_nr5g_band"` | radio.band | **READ** | Список диапазонов NR в режиме NSA. | Отчёт, _quectel_common2 |
| `AT+QNWPREFCFG="nsa_nr5g_band",<bands>` | radio.band | **MUTATING** | Выбор диапазонов NR NSA. На RM551EGL00AAR02A02M8G переходы 77↔78 проверили без переподключения. | Отчёт №24 |
| `AT+QNWPREFCFG="nr5g_band"` | radio.band | **READ** | Список диапазонов NR в режиме SA. | Отчёт, _quectel_common2 |
| `AT+QNWPREFCFG="nr5g_band",<bands>` | radio.band | **MUTATING** | Выбор диапазонов NR SA. По руководству настройки сохраняются автоматически. Применимость проверяют для конкретной модели и прошивки. | Отчёт №24 и руководство Quectel |
| `AT+QNWPREFCFG="mode_pref"` | radio.mode | **READ** | Приоритет технологий связи. | Отчёт, _quectel_common2 |
| `AT+QNWPREFCFG="mode_pref",<AUTO\|WCDMA\|LTE\|LTE:NR5G\|NR5G>` | radio.mode | **MUTATING** | Выбор технологии с помощью текстовых значений новых моделей Quectel. | Отчёт, _quectel_common2 |
| `AT+QNWLOCK="common/4g"` | cell.lock | **READ** | Чтение привязки LTE, если прошивка возвращает описанный формат. | Отчёт, _quectel_common2 |
| `AT+QNWLOCK="common/4g",1,<EARFCN>,<PCI>` | cell.lock | **MUTATING** | Привязка к одной соте LTE. Нужны оба параметра, EARFCN и PCI. | Отчёт, _quectel_common2 |
| `AT+QNWLOCK="common/4g",0` | cell.lock | **MUTATING** | Снятие привязки LTE. | Отчёт, _quectel_common2 |
| `AT+QNWLOCK="save_ctrl",1,1` | cell.lock.persistence | **HIGH** | Сохранение привязки после перезагрузки. Требует решения оператора. | Отчёт, _quectel_common2 |
| `AT+CPMS?` | sms.storage | **READ** | Чтение хранилища SMS. В отчёте №28 при остановке трафика CPMS? завис в состоянии D. Сам запрос только читает данные, но повторные одновременные обращения к AT-порту могут конфликтовать на этой прошивке. | Отчёт №28 |

### Подключение и особенности работы

- QModem перечисляет для RM551E-GL по USB QMI/GobiNet/ECM/MBIM/RNDIS/NCM и по PCIe QMI/GobiNet/MBIM. Фактический набор интерфейсов нужно проверить на устройстве.
- В профиле USB 2c7c:0122 VID:PID определяют по текущему пути в sysfs, а протокол — функциями профиля. Номера tty не идентифицируют устройство.
- В отчёте №24 на RM551EGL00AAR02A02M8G настройки LTE/NR через QNWPREFCFG вступали в силу сразу. Повторное чтение надёжнее пустого ответа sms_tool об успехе.
- В отчёте №28 на RM551EGL00AAR02A02M8G_01.001.01.001 через USB/qmiraw при регулярном опросе AT передача данных зависала значительно чаще. ModemManager был приостановлен, портами управляло приложение.
- Автор №28 наблюдал похожий сбой на другом устройстве с PCIe/MHI. Возможна ошибка прошивки, но оснований распространять вывод на все RM551E нет.
- В общем профиле нет привязки common/5g без подтверждения её работы на устройстве. Одного обнаружения команды недостаточно для добавления настройки 5G.

## Дополнительные команды производителей

Здесь приведены сведения по конкретным семействам. Более обширные таблицы QModem и сторонних скриптов доступны в [справочнике](AT-REFERENCE.md). Применимость каждой команды зависит от модели.

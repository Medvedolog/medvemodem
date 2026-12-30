# 🐻 Модемный зоопарк

**Русский** · [English](README.en.md) · [Документация](../README.md)

Здесь собраны сведения о модемах для OpenWrt. По модели или USB-идентификатору можно найти варианты подключения, назначение портов и известные проблемы. В карточках указано, на каких устройствах и прошивках наблюдали такое поведение.

**Начните со [сводного каталога](CATALOG.md).** В исходных данных 226 аппаратных идентификаторов, 45 наблюдений о составе USB-интерфейсов и 131 запись из базы моделей QModem. Наличие модели в справочнике ещё не означает, что мы проверили её с MedveModem.

## Справочники

- [Антенные разъёмы и их маркировка](ANTENNA-CONNECTORS.md)
- [Состав USB-интерфейсов, переключение режимов, fastboot и EDL](COMPOSITION-AND-BOOT-MODES.md)
- [AT-команды по моделям и риски их применения](AT-COMMANDS.md)
- [Шаблоны AT-команд из QModem и других проектов](AT-REFERENCE.md)
- [Голосовые вызовы](VOICE.md)
- [Наблюдения из Telegram](TELEGRAM-FIELD-NOTES.md) — из 34 739 сообщений для поиска отобрали 1 090 технических записей.
- [Отчёты с 4PDA](4PDA-FIELD-NOTES.md) — 119 наблюдений и 44 сценария для повторной проверки.

## Модели и семейства

- [Fibocom FM350 / RW350](modems/fibocom-fm350.md)
- [Foxconn T99W175](modems/foxconn-t99w175.md)
- [Quectel RM520N / RM5xx Qualcomm 5G](modems/quectel-rm520n.md)
- [Foxconn T77W968 / Dell DW5821e](modems/foxconn-t77w968.md)
- [Quectel EC25 / EG25 / EP06 / EM12 LTE](modems/quectel-lte-ec25-ep06-em12.md)
- [Fibocom L850 / L860 Intel XMM](modems/fibocom-l850-l860.md)
- [Fibocom FM150 / FM160 Qualcomm 5G](modems/fibocom-fm150-fm160.md)
- [Quectel RM551E-GL — USB и PCIe, смена диапазонов без перезапуска, конфликты при опросе AT-порта](modems/quectel-rm551e.md)
- [Quectel RM530N-GL — Release 16, Sub-6 и mmWave, подключение по USB и PCIe](modems/quectel-rm530n.md)
- [Fibocom FM190W-GL — поколение SDX75, подключение по USB и PCIe](modems/fibocom-fm190w.md)
- [Fibocom FM650-CN — различия ревизий UNISOC V510 и V516](modems/fibocom-fm650.md)
- [Compal RXM-G1 / SG500M2-X / VOS5G](modems/compal-rxm-g1.md)
- [Sierra EM9190 / EM9191 / EM9291](modems/sierra-em919x.md)
- [SIMCom SIM7100 / SIM7600 / SIM79xx](modems/simcom-sim7x.md)
- [ZTE MF79 / MF286 / Tenda MF6 / OLAX](modems/zte-mf-family.md)
- [Huawei E3372 / HiLink](modems/huawei-hilink.md)
- [MikroTik R11e-LTE](modems/mikrotik-r11e.md)
- [Telit LM960 / LN960 / FN990](modems/telit-lm-fn.md)
- [iPhone в режиме USB-модема](modems/iphone-tether.md)
- [TD Tech MT5700M-CN — NCM, AT-команды в стиле Huawei, профиля пока нет](modems/tdtech-mt5700.md)
- [Foxconn T99W373](modems/foxconn-t99w373.md)
- [Foxconn T99W640](modems/foxconn-t99w640.md) · [AT-команды и диагностика](modems/foxconn-t99w640-at-diag.md)
- [МегаФон MF150-4](modems/megafon-mf150-4.md)
- [Устройства на MSM8916 с OpenWrt](modems/msm8916-openwrt-stick.md)
- [UZ801 и UFI](modems/uz801-ufi.md)

## Как оценить достоверность сведений

- **verified** — мы проверили устройство с конкретной версией прошивки.
- **multi-source** — факт независимо подтвердили несколько источников.
- **reference** — данные взяты из внешнего источника. Сами мы их пока не проверяли.
- **hazard** — возможны потеря управления, конфликт идентификаторов или необратимые изменения.
- **experimental** — синтаксис команды известен частично или её действие подтверждено лишь косвенно.
- **contradictory** — источники расходятся. Мы приводим обе версии.

## Откуда берутся данные

Сведения о портах и режимах USB взяты из отчётов пользователей и открытых проектов. В QModem мы сверяем правила выбора портов, команды производителей, порядок доступа к AT-порту и обработку SMS. Документация Quectel и Fibocom помогает различать поколения модемов, радиовозможности и физические интерфейсы. Состав интерфейсов в OpenWrt нужно проверять отдельно.

Из обсуждений в Telegram за 2023–2026 годы и архива 4PDA от 15 октября 2026 года мы отобрали результаты диагностики, описания сбоев и способы восстановления. Переписку целиком не публикуем. **Команды из отчётов автоматически не выполняются.**

### Как обновляется справочник

В исходном проекте аппаратные данные хранятся в `profiles/catalog/`, материалы источников — в `reference/evidence/`, связи между ними — в `docs/catalog-provenance.json`. Группировка моделей и пояснения находятся в `reference/modem-zoo/`.

После исправления исходных данных страницы собирают командой `python3 tools/build_modem_zoo.py`. Параметр `--check` и тест `tests/test_modem_zoo.py` помогают обнаружить расхождения с исходниками.

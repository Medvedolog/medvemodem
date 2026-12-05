# MedveModem 0.16.0 Alpha 1 r38 — T99W175 ошибочно определяется как `generic-qmi`

**Тип:** дефект идентификации аппаратного профиля / ложный fallback  
**Приоритет:** P1 для корректного выбора профиля; P2 для улучшения диагностики и ручного override  
**Затронутая версия:** `v0.16.0-alpha1-r38` (исходники проверены по соответствующему тегу)  
**Область:** `profiles/generic/foxconn-t99w175-qmi.json`, `src/profile.c`, `src/medvemodemd.c`, LuCI  
**Статус:** полевой дефект подтверждён; причина с высокой вероятностью локализована; точное значение поля `ModemManager manufacturer` в исходном отчёте ещё нужно приложить.  
**Репозиторий не изменялся.**

## 1. Краткое описание

Foxconn T99W175 с прошивкой семейства `T99W175.F0.6.0.0.6.GC.004`, в USB-композиции QMI `05c6:9025` на интерфейсе `qmi_wwan`, был определён как общий профиль `generic-qmi`, хотя в поставке присутствует специализированный профиль `foxconn-t99w175-qmi`.

В поле у тестера после локального исправления JSON-файла профиля и обновления состояния был получен результат:

```text
OK: T99W175 profile patched
Backup: /root/foxconn-t99w175-qmi.json.before-fix

$ ubus call medvemodem devices '{}' | jsonfilter -e '@.devices[*].profile.id'
foxconn-t99w175-qmi
foxconn-t77w968-dell-81d7
```

Вторая строка относится к **другому** обнаруженному модему, T77W968; это не второй профиль T99W175.

**Вывод:** файл профиля и резолвер способны выбрать `foxconn-t99w175-qmi`; сбой лежит в исходных условиях сопоставления, а не в принципиальном отсутствии поддержки QMI или этой архитектуры OpenWrt. Результат после исправления подтверждён, но изменялись **два поля** (ограничение на производителя удалялось, строка модели уточнялась), поэтому чистый A/B-тест каждого отдельного изменения пока не выполнен.

## 2. Данные полевого устройства

| Параметр | Наблюдение |
|---|---|
| Модем | Foxconn T99W175 / Dell-OEM-семейство Qualcomm Snapdragon X55 |
| `mmcli` model | `Thales Snapdragon X55` |
| Версия firmware | `T99W175.F0.6.0.0.6.GC.004 056 1 [Jan 19 2024 09:00:00]` |
| USB VID:PID | `05c6:9025` |
| Драйвер данных | `qmi_wwan` |
| Сетевой интерфейс | `wwan0` |
| QMI control | `/dev/cdc-wdm0` |
| USB manufacturer (полевой отчёт) | `Microsoft` |
| ModemManager manufacturer | **Не зафиксирован в доступной выписке**; не приравнивать автоматически к USB manufacturer |
| Исходный профиль | `generic-qmi`, `fit: generic`, score около `70` |
| После локальной правки | `foxconn-t99w175-qmi` |
| AT tty | В предоставленной диагностике не был подтверждён рабочий последовательный порт |

**Важно:** `USB manufacturer = Microsoft` — это USB-строка устройства, а профиль проверяет **другое поле**, `mm_manufacturer_contains`, из ModemManager. Нельзя утверждать, что ModemManager точно отдал `Microsoft`, пока это не показано в `mmcli`.

## 3. Первопричина в r38

### 3.1. Слишком строгий аппаратный профиль

Файл: [`profiles/generic/foxconn-t99w175-qmi.json`](https://github.com/Medvedolog/medvemodem/blob/v0.16.0-alpha1-r38/profiles/generic/foxconn-t99w175-qmi.json)

```json
"match": {
  "bus": "usb",
  "vid": "05c6",
  "pid": "9025",
  "drivers_any": ["qmi_wwan"],
  "mm_manufacturer_contains": "DELL",
  "mm_model_contains": "Snapdragon X55"
}
```

`mm_model_contains = "Snapdragon X55"` **уже подходит** к полевой строке `Thales Snapdragon X55`. Дополнительно менять её на строгое `Thales Snapdragon X55` для постоянного исправления **не требуется** и даже нежелательно: это сузит поддержку других OEM-вариантов.

Проблемное требование — `mm_manufacturer_contains: "DELL"`: его значение может отсутствовать или отличаться для Thales/Foxconn/OEM-варианта. Подмена OEM-строки не обязана отражать аппаратную платформу.

### 3.2. `score_match()` не допускает частичного совпадения

Файл: [`src/profile.c`](https://github.com/Medvedolog/medvemodem/blob/v0.16.0-alpha1-r38/src/profile.c), функция `score_match()`, около строк 273–363.

```c
if (json_object_object_get_ex(match, "mm_manufacturer_contains", &o)) {
    const char *s = json_object_get_string(o);
    if (!mm_manufacturer || !s || !strcasestr(mm_manufacturer, s))
        return -1;
    score += 60;
    add_reason(reasons, "mm-manufacturer");
}
```

Здесь `return -1` **полностью исключает профиль**, несмотря на совпавшие `05c6:9025`, `qmi_wwan` и модель `Snapdragon X55`. Это не понижение score и не неопределённое совпадение: кандидат отсутствует в успешной выборке.

При исключении специализированного профиля подходит базовый [`profiles/generic/qmi.json`](https://github.com/Medvedolog/medvemodem/blob/v0.16.0-alpha1-r38/profiles/generic/qmi.json):

```json
"match": { "bus": "usb", "drivers_any": ["qmi_wwan"] }
```

Его score равен `20 (USB) + 50 (driver) = 70`, что соответствует полевому результату. Для специализированного профиля без проверки `DELL` ожидаемый score: `20 + 80 (VID) + 100 (PID) + 50 (driver) + 80 (MM model) = 330`. В исходном варианте при полном совпадении всех условий было бы `390`. Эти числа — расчёт по коду, а не снятые после исправления показания.

### 3.3. Другие особенности резолвера

- `mm_profile_resolve_usb_enriched()` выбирает кандидата по наибольшему score. Равный лучший score может дать `ambiguous`, при котором операционные поля не применяются.
- `src/medvemodemd.c::profile_from_mm_read()` передаёт `mm.manufacturer` и `mm.model`, но **не передаёт `mm.revision` / firmware revision**.
- В `src/profile.c::valid_match()` разрешены `mm_manufacturer_contains`, `mm_model_contains` (строка либо массив), `drivers_any`, USB-поля. Ключ `mm_revision_contains` **в r38 не поддерживается** и при добавлении без изменения валидатора приведёт к отбрасыванию профиля.
- Результат резолвера мемоизируется; после изменения JSON обновляется при следующей проверке кэша профилей (приблизительно раз в минуту). Перезапуск службы для полевого исправления не потребовался.

## 4. Почему ошибка функционально значима

`generic-qmi` сохраняет общий QMI-канал, но не предоставляет специфичные свойства T99W175:

- `hints.at_interface_numbers: [2]` — подсказку интерфейса для AT-порта;
- `policy.mm_ports: "control"` — особенности владения портами;
- описание привязки `option` для отдельных USB-интерфейсов;
- `sim_slots.via: foxconn`, `radio.dialect: foxconn-sdx`;
- ограничения recovery и операторский сценарий FCC unlock.

**Не считать все эти функции автоматически неработоспособными:** их фактическая доступность зависит от порта, драйвера, ModemManager, прошивки и политик безопасности. Но при выборе generic-профиля специализированные поля не применяются.

**Отдельная неисправность:** даже после правильного сопоставления профиля `at_interfaces: [2]` не создаёт `/dev/ttyUSB*` само по себе. Если драйвер `option` не привязан к нужным интерфейсам, AT, SMS, USSD и специфическая телеметрия могут остаться недоступны. Исправление идентификации нельзя объявлять исправлением драйверов.

## 5. Минимальный постоянный фикс (предложение)

Убрать OEM-зависимость из QMI-профиля и сохранить уже достаточные наблюдаемые ограничения:

```diff
--- a/profiles/generic/foxconn-t99w175-qmi.json
+++ b/profiles/generic/foxconn-t99w175-qmi.json
@@
     "drivers_any": [
       "qmi_wwan"
     ],
-    "mm_manufacturer_contains": "DELL",
     "mm_model_contains": "Snapdragon X55"
```

Для `Thales Snapdragon X55` оставшееся `mm_model_contains` подходит без изменения. Это **предлагаемый фикс**, а не уже внесённый коммит.

### Безопасность сопоставления

Семейство T99W175 документировано в нескольких USB-композициях (`05c6:9025` QMI, `05c6:90d5` MBIM, `1e2d:00b3/00b7`). В документации проекта есть предупреждение о пересечениях отдельных USB ID с Compal RXM-G1: например, `05c6:90d5` и `1e2d:00b7`. **Не следует переносить правила QMI `05c6:9025` на все VID:PID семейства** и автоматически назначать Foxconn AT-диалект по одному `Qualcomm X55` без USB-контекста.

Если ModemManager пока не сообщил модель, безопасно временно оставлять `generic-qmi`, затем повторять классификацию после получения MM identity; не назначать опасные действия по одному PID.

## 6. Устойчивое решение для Alpha 2

1. **Отделить обязательные аппаратные инварианты от необязательных идентификационных подсказок.** VID:PID, действующий драйвер/композиция и подтверждающая модель должны давать надёжный match, а OEM manufacturer — использоваться как дополнительный сигнал, если это безопасно.
2. **Расширить модель диагностики.** В ответе о профиле показывать `selected`, `candidate`, `score`, `fit`, `reasons`, а для отклонённых кандидатов — конкретный `rejected_by` (`mm_manufacturer_missing`, `mm_manufacturer_mismatch`, `driver_mismatch` и т. п.). Сейчас score-механизм не раскрывает причины отсева отклонённых профилей.
3. **Дать пользователю ручной override профиля в LuCI для конкретного device_id.** По умолчанию — авто. Показывать список совместимых профилей и несоответствия. Реализовать явный возврат в авто, сброс при смене физического устройства и аудит применения. Не делать override глобальным для всех модемов с одним VID:PID.
4. **Разделить выбор профиля и рискованные действия.** Ручной выбор не должен автоматически запускать `new_id`, bind/rebind, USB reauthorize, FCC unlock, AT-запись или reset. Разрешение каждого такого шага должно проверяться отдельно.
5. **Дополнительный firmware-сигнал — только при необходимости и с поддержкой в коде.** Если будет введён `mm_revision_contains` (или более узкий идентификатор), сначала расширить валидатор и передачу фактического revision, добавить тесты; не добавлять неизвестный ключ непосредственно в JSON r38.

## 7. Минимальные диагностические команды для тестера

Все команды ниже **только читают** состояние:

```sh
# 1. Идентификаторы и модель, полученные ModemManager
mmcli -L
mmcli -m 0 -K | grep -Ei 'manufacturer|model|revision|port'
# NB: индекс 0 — лишь пример; в системе с несколькими модемами взять индекс из mmcli -L.

# 2. Что выбрал MedveModem
ubus call medvemodem devices '{}' | jsonfilter -e '@.devices[*].profile.id'

# 3. Существует ли специализированный профиль и какие у него условия
cat /usr/share/medvemodem/profiles/generic/foxconn-t99w175-qmi.json

# 4. Доступные USB serial/AT порты — отдельно от выбора профиля
ls -l /dev/ttyUSB* /dev/cdc-wdm* 2>/dev/null
```

Для воспроизведения исходной причины обязательно сохранить **оба независимых поля** из ModemManager: `manufacturer` и `model`. В исходной полевой выписке присутствует `model: Thales Snapdragon X55`, но нет достоверного MM manufacturer.

## 8. Матрица регрессионных тестов

| Сценарий | Ожидается |
|---|---|
| `05c6:9025`, `qmi_wwan`, MM model `Thales Snapdragon X55`, MM manufacturer отсутствует | `foxconn-t99w175-qmi`, exact |
| То же, MM manufacturer = `Thales` | `foxconn-t99w175-qmi`, exact |
| То же, MM manufacturer = `DELL` | `foxconn-t99w175-qmi`, exact |
| То же, MM manufacturer = `Foxconn` | `foxconn-t99w175-qmi`, exact |
| `05c6:9025`, `qmi_wwan`, MM model неизвестна | Не назначать специфический профиль без достаточного подтверждения; generic до уточнения |
| `05c6:9025`, `qmi_wwan`, MM model явно другая | Не выбирать Foxconn только по USB ID |
| `05c6:90d5`, `cdc_mbim`, известная Compal model | Compal MBIM при подтверждённом более точном совпадении |
| `05c6:9025`, другой data driver, не `qmi_wwan` | Не выбирать T99W175 QMI профиль |
| Повторная классификация после появления MM identity | Безопасный переход generic → exact |
| Правка JSON на работающем устройстве | Новое решение после обновления кэша, без обязательной перезагрузки |
| Правильный профиль, но tty не создан | Профиль exact; отдельная диагностика драйвера/AT-порта |
| Несколько модемов (`T99W175` + `T77W968`) | Корректная привязка индивидуальных профилей к устройствам |

Для CI критично тестировать **реальную функцию** `score_match()` / `mm_profile_resolve_usb_enriched()`, а не только валидность JSON или наличие файла в каталоге. Включить негативные тесты на ложные OEM-совпадения.

## 9. Критерии приёмки

- Без локальной ручной модификации на проверенном T99W175 в QMI-композиции выбран `foxconn-t99w175-qmi` вместо `generic-qmi`.
- Правильное поведение сохраняется при `DELL`, `Thales`, `Foxconn` и отсутствующем MM manufacturer, если модель действительно подтверждена.
- При отсутствии подтверждённой модели остаётся безопасный fallback, без применения Foxconn-specific операций.
- LuCI и диагностический отчёт позволяют понять **почему** профиль принят или отвергнут.
- AT-порты и драйверы проверяются отдельно; нельзя считать профильную починку доказательством исправной AT-связи.
- Гарантировано отсутствие автоматического FCC unlock, USB rebind или AT-записи только из-за совпадения профиля.
- Предлагаемый LuCI override имеет явное подтверждение и кнопку возврата к автоматике.

## 10. Источники в репозитории

- [T99W175 QMI profile — r38](https://github.com/Medvedolog/medvemodem/blob/v0.16.0-alpha1-r38/profiles/generic/foxconn-t99w175-qmi.json)
- [Generic QMI profile — r38](https://github.com/Medvedolog/medvemodem/blob/v0.16.0-alpha1-r38/profiles/generic/qmi.json)
- [Matcher and validation — src/profile.c](https://github.com/Medvedolog/medvemodem/blob/v0.16.0-alpha1-r38/src/profile.c)
- [Profile enrichment, memoization — src/medvemodemd.c](https://github.com/Medvedolog/medvemodem/blob/v0.16.0-alpha1-r38/src/medvemodemd.c)
- [Modem Zoo: Foxconn T99W175](https://github.com/Medvedolog/medvemodem/blob/v0.16.0-alpha1-r38/docs/modem-zoo/modems/foxconn-t99w175.md)
- [Общая страница релиза r38](https://github.com/Medvedolog/medvemodem/releases/tag/v0.16.0-alpha1-r38)

---

**Граница подтверждения:** локальная правка у тестера доказала, что профиль можно успешно выбрать, но исходный MM manufacturer не был приведён, а два условия были изменены одновременно. Для окончательной изоляции достаточно проверить только удаление `mm_manufacturer_contains` при сохранении исходного `mm_model_contains: Snapdragon X55` и снять исходное значение `mmcli manufacturer`. Код репозитория не править, пока разработчик не примет изменение.
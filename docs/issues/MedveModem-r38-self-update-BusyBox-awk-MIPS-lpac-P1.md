# P1 — MedveModem r38: ложное «нет сборки» в self-update, LuCI и установке lpac на MIPS

**Проект:** Medvedolog/medvemodem  
**Версия:** `v0.16.0-alpha1-r38`  
**Приоритет:** P1 — сломан выбор релиза для проверки обновлений и установки дополнительных компонентов.  
**Состояние:** подтверждено полевыми логами двух роутеров; первопричина независимо воспроизведена с BusyBox 1.37.0 на тестовом JSON.  
**Репозиторий не изменялся.**

## Краткий вывод

`self-update` сообщает `no build` даже при наличии совместимых архивов в опубликованном GitHub Release. Проблема проявилась на **aarch64_generic** (экран обновлений LuCI) и на **mipsel_24kc** (установка опционального `lpac` из LuCI). В обоих случаях используется одна цепочка `self-update → check() → pick() → assets()`.

**Важно:** первоначальный SSH-установщик `medvemodem-install.sh` — отдельная реализация выбора релиза. У MIPS-тестера она корректно скачала и установила r38; сломалась последующая установка `lpac` через `pkg-install → self-update addon lpac`. Не следует объявлять неподдерживаемой MIPS-платформу или весь SSH-инсталлятор.

Архивы в опубликованном [релизе r38](https://github.com/Medvedolog/medvemodem/releases/tag/v0.16.0-alpha1-r38):

```text
medvemodem-0.16.0-alpha1-r38-aarch64_generic-25.12.6.tar.gz
medvemodem-0.16.0-alpha1-r38-mipsel_24kc-25.12.6.tar.gz
SHA256SUMS
```

## Полевой случай 1 — LuCI, ARM64

- Роутер: имя узла `R3S-Himki`; аппаратную модель следует подтвердить отдельно через `ubus call system board`.
- ОС: OpenWrt **25.12.6**, `apk`, архитектура **`aarch64_generic`**, BusyBox **1.37.0**.
- Установлены `medvemodem`, `luci-app-medvemodem`, `medvemodem-bot`, `luci-app-medvemodem-bot`: все **`0.16.0_alpha1-r38`**.
- Дата теста: **05.12.2026**, около 19:20–19:29 по часам роутера.

Фактические данные:

```text
$ /usr/libexec/medvemodem/self-update check
"latest":"","tag":"","error":"no build for aarch64_generic on OpenWrt 25.12 in the release releases","newer":false

$ ls -lh /tmp/medvemodem/update/releases.json
-rw------- ... 316.5K ... releases.json

$ jsonfilter -i /tmp/medvemodem/update/releases.json -e '@[0].tag_name'
v0.16.0-alpha1-r38

$ jsonfilter -i /tmp/medvemodem/update/releases.json -e '@[0].assets[*].name' | grep -E 'aarch64_generic|SHA256SUMS'
medvemodem-0.16.0-alpha1-r38-aarch64_generic-24.10.8.tar.gz
medvemodem-0.16.0-alpha1-r38-aarch64_generic-25.12.6.tar.gz
SHA256SUMS

$ cat /tmp/medvemodem/update/latest
error release 1796488172 no build for aarch64_generic on OpenWrt 25.12 in the release releases
```

**Факт:** доступ к GitHub работает, JSON успешно загружен, `jsonfilter` на роутере находит требуемый архив. Сбой локализован в выборе ассета самим `self-update`. Число `1796488172` — Unix timestamp проверки, не идентификатор GitHub Release.

**Ожидаемо:** при установленной r38 и отсутствии нового релиза LuCI должна писать «Установлена актуальная версия r38; обновлений нет», а не «доступно неизвестно / нет сборки».

## Полевой случай 2 — MIPS, установка lpac из LuCI

- ОС: OpenWrt **25.12.5**, пакетный менеджер **`apk`**, архитектура **`mipsel_24kc`**.
- Соответствующий архив релиза построен SDK **25.12.6**.
- Основной SSH-установщик успешно скачал `medvemodem-0.16.0-alpha1-r38-mipsel_24kc-25.12.6.tar.gz`, проверил SHA256, выполнил dry-run и установил `medvemodem`, LuCI, ModemManager и зависимости.
- Последующая установка опциональной сборки `lpac` из LuCI завершилась:

```text
Роутер: OpenWrt 25.12.5, пакеты: apk
lpac: собственная сборка MedveModem, из её выпуска
Проверка релизов: Medvedolog/medvemodem, пакет lpac
ОШИБКА: release 1796448822 no build for mipsel_24kc on OpenWrt 25.12 in the release releases
ОШИБКА: lpac не установлен (см. выше)
```

**Связь с первым случаем подтверждается исходниками:** `files/usr/libexec/medvemodem/pkg-install` вызывает `"$SELFUP" addon "$id" ...`; функция `addon()` в `self-update` использует общую функцию `check()` и тот же `pick()`. Поэтому ложное «нет сборки» у обоих тестеров имеет **общий дефектный путь**. Реальный файл `releases.json` с MIPS-роутера пока не приложен, поэтому независимой полевой проверки содержимого GitHub API именно на нём ещё нет.

**Не путать с совместимостью SDK:** прошивка 25.12.5 и SDK 25.12.6 отличаются патч-версией. Это отдельный риск совместимости зависимостей/ABI, который проверяется позднее при dry-run. Он **не объясняет** текущий `no build`: селектор ищет ветку `25.12.x`, требуемый архив опубликован, а до проверки зависимостей `lpac` выполнение не дошло.

## Техническая первопричина

В файле [`files/usr/libexec/medvemodem/self-update`](https://github.com/Medvedolog/medvemodem/blob/v0.16.0-alpha1-r38/files/usr/libexec/medvemodem/self-update), функция `assets()` (около строки 114), GitHub JSON разбирается через `awk` и нестандартный разделитель записей:

```awk
assets() {
    awk 'BEGIN { RS = "[,{}\\[\\]]" }
        /"tag_name"[ \t]*:/ { v = $0; sub(/.*"tag_name"[ \t]*:[ \t]*"/, "", v); sub(/".*/, "", v); tag = v }
        /"browser_download_url"[ \t]*:/ { v = $0; sub(/.*"browser_download_url"[ \t]*:[ \t]*"/, "", v); sub(/".*/, "", v)
            if (tag != "") print tag, v }' "$1"
}
```

В **BusyBox awk 1.37.0** выражение `RS = "[,{}\\[\\]]"` не разбивает компактный JSON на записи ожидаемым образом. `assets()` теряет ссылки на релизные архивы, `pick()` возвращает пустую строку, а `check()` формирует ложную ошибку `no build`.

### Независимое воспроизведение

На отдельной Linux-системе запущен именно **BusyBox 1.37.0** (Debian build, не тот же бинарник с роутера). На компактном синтетическом JSON с одним тегом, `HIGHLIGHTS.txt`, ARM64- и MIPS-архивами и `SHA256SUMS`:

| Вариант | Результат `assets()` | Результат `pick()` для ARM64 |
|---|---|---|
| `RS = "[,{}\\[\\]]"` | Выдана только последняя ссылка (`SHA256SUMS`) | Пусто, возникает `no build` |
| `RS = "[,{}]"` | Выданы все четыре ссылки | Найдены `aarch64_generic-25.12.6` и `SHA256SUMS` |

На системном `mawk` исходное выражение отработало нормально. Это объясняет, почему проверка на обычном Linux может не обнаружить ошибку на OpenWrt. **Полный end-to-end прогон исправленного скрипта на обоих роутерах пока не предоставлен.**

## Исправление для разработчика

### 1. Срочный минимальный патч

```diff
--- a/files/usr/libexec/medvemodem/self-update
+++ b/files/usr/libexec/medvemodem/self-update
@@
-assets() {
-    awk 'BEGIN { RS = "[,{}\\[\\]]" }
+assets() {
+    awk 'BEGIN { RS = "[,{}]" }
```

Патч проверен на синтетическом примере в BusyBox 1.37.0 и позволяет селектору найти нужный архив. Это **тактический workaround**, не долговременный формат JSON-парсинга. При ручном применении на роутере сделать резервную копию файла; обновление пакета может перезаписать локальную правку.

### 2. Постоянное исправление

1. Заменить ручной разбор JSON GitHub через `awk` на `jsonfilter` OpenWrt или полноценный JSON-парсер, **с сохранением связи релиз → его ассеты**. Не соединять архив из одного релиза с `SHA256SUMS` другого.
2. При выборе учитывать `tag_name`, `draft`, `published_at`, URL целевого архива и наличие `SHA256SUMS`. Поддерживать опубликованные prerelease.
3. Различать ошибки `release_api_unavailable`, `invalid_release_json`, `no_compatible_asset`, `missing_sha256_manifest` и `dependency_failure`; не выдавать «нет сборки» при ошибке парсинга.
4. После выбора архива для `lpac` проверять оба пакета `medvemodem-lpac` и `medvemodem-lpac-uqmi`, SHA256 и dry-run зависимостей до установки.
5. По возможности унифицировать селектор для SSH-установщика, LuCI и дополнительных компонентов, сохранив проверки архитектуры, ABI и контрольной суммы.

## Регрессионные тесты и критерии приёмки

Тестировать **реальные `assets()` и `pick()`** на BusyBox awk 1.37.x, с JSON нескольких релизов; не ограничиваться `mawk/gawk` или статическим `grep` исходника.

| Сценарий | Ожидается |
|---|---|
| r38 / `aarch64_generic` / OpenWrt 25.12.6 | Выбран архив `aarch64_generic-25.12.6` и `SHA256SUMS` |
| r38 / `mipsel_24kc` / OpenWrt 25.12.5 | Выбран архив SDK `mipsel_24kc-25.12.6`; дальше отдельный dry-run зависимостей |
| r38 / `aarch64_cortex-a53`, `x86_64` / 25.12.6 | Выбраны соответствующие архивы |
| Поддерживаемые архитектуры / 24.10.x | Выбран SDK-архив 24.10.8 |
| Ошибочный, пустой, неполный JSON | Ошибка API или парсинга, а не «нет сборки» |
| Отсутствует подходящий ассет | Настоящее «нет совместимого архива» |
| r38 уже установлена, нового релиза нет | LuCI: «актуальная версия», `newer=false`, без ошибки |
| `self-update addon lpac` на MIPS | Доходит до SHA256, комплекта APK и проверки зависимостей |
| Несколько релизов, черновики, prerelease | Выбирается корректный опубликованный релиз с его собственными ассетами |

**Приёмка:** проблема исправлена, когда R3S-Himki больше не видит ошибку обновления, а MIPS-роутер перестаёт падать на этапе поиска `lpac` и доходит до штатной проверки зависимостей. Успешная установка `lpac` на OpenWrt 25.12.5 зависит ещё от совместимости библиотек и проверяется отдельно.

## Ограничения безопасности

- Не подменять архитектуру или SDK на случайный архив и не обходить проверку SHA256.
- Не применять `--force` для игнорирования конфликтующих зависимостей APK.
- Не использовать сохранённые ссылки на ассеты другого релиза.
- Не требовать переустановки уже установленной r38 ради исправления экрана обновлений.

## Связанные исходники

- [self-update r38](https://github.com/Medvedolog/medvemodem/blob/v0.16.0-alpha1-r38/files/usr/libexec/medvemodem/self-update)
- [pkg-install r38](https://github.com/Medvedolog/medvemodem/blob/v0.16.0-alpha1-r38/files/usr/libexec/medvemodem/pkg-install)
- [SSH-инсталлятор r38](https://github.com/Medvedolog/medvemodem/blob/v0.16.0-alpha1-r38/medvemodem-install.sh)
- [Матрица релизной сборки r38](https://github.com/Medvedolog/medvemodem/blob/v0.16.0-alpha1-r38/.github/workflows/build.yml)
- [Текущие тесты SSH-установщика](https://github.com/Medvedolog/medvemodem/blob/v0.16.0-alpha1-r38/tests/test-installer-release-selection.sh)

**Отдельные UX-вопросы** (язык SSH-установщика, показ модели роутера/версии/архитектуры перед установкой) можно оформить другим тикетом; они не являются причиной данного сбоя.
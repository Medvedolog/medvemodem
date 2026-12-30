# Модемный зоопарк · Сводный каталог

[← Модемный зоопарк](README.md) · **Русский** · [English](CATALOG.en.md)

Здесь перечислены модели из базы QModem и USB-идентификаторы из сторонних скриптов и отчётов. **Поддержку каждой модели в MedveModem нужно проверять отдельно.**

## База моделей QModem

### fibocom

`fm150-ae`, `fm160-cn`, `fm160-eau`, `fm160-na`, `fm170-eau`, `fm190w-gl`, `fm350-gl`, `fm350-gl-00`, `fm350r-gl`, `fm650-cn`, `l610-eu`, `nl668`, `nl678`, `rw350r-gl`

### foxconn

`t77w968`, `t99w175`, `t99w368`, `t99w373`, `t99w640`

### gosuncn

`gm800`, `me3630-w`

### huawei

`mh5000-31`, `mh5000-82`, `mh5000-82m`, `mt5700m-cn`, `mt5710_cn`, `s10`

### meig

`srm815`, `srm821`, `srm825`, `srm825n`

### neoway

`n510m`

### openluat

`air724ug`

### quectel

`ag598eeu`, `ec200a`, `ec20f`, `ec21`, `ec25`, `eg25`, `em05`, `em05-cn`, `em12`, `em120k`, `em160r-gl`, `ep06`, `mh8001-eu`, `rg200u-cn`, `rg500q-ea`, `rg501q-eu`, `rg520f-eb`, `rg520f-eu`, `rg520f-jo`, `rg520n-eb`, `rg520n-eu`, `rg530f-na`, `rg650v-eu`, `rg801`, `rm500q-ae`, `rm500q-cn`, `rm500q-gl`, `rm500s-ce`, `rm500u-cn`, `rm500u-cnv`, `rm500u-ea`, `rm502q-ae`, `rm502q-gl`, `rm505q-ae`, `rm510q-gl`, `rm510q-glha`, `rm520f-bl`, `rm520f-gl`, `rm520n-cn`, `rm520n-eu`, `rm520n-gl`, `rm521f-gl`, `rm530n-gl`, `rm551e-gl`

### sierra

`em9190`, `em9291`, `mc7354`, `mc7355`

### simcom

`a7605c`, `a8200c-m2`, `simcom_a8200_serias`, `simcom_d8200g`, `simcom_sim8200ea-m2`, `simcom_sim8202g-m2`, `simcom_sim8380g-m2`

### telit

`fn990a40`

### thales

`mv32-w-a`, `mv32-w-b`

## Состав USB-интерфейсов по данным отчётов и старых скриптов

- **3372h** — `12d1:108a`, `12d1:14db`, `12d1:14dc`, `12d1:1506`, `12d1:155e`, `12d1:1566`
- **e392** — `12d1:1506`
- **em160** — `2c7c:0620`
- **ep06** — `2c7c:0306`
- **fm350** — `0e8d:7126`, `0e8d:7127`
- **fn990a28** — `1bc7:1070`
- **generic-hilink** — `05c6:90b4`, `05c6:f00e`, `0e8d:2004`, `1286:4e31`, `19d2:0557`, `19d2:0558`, `22d9:276a`, `2717:ff80`, `2d95:600a`, `2ecc:3012`
- **l830** — `2cb7:0210`
- **l850** — `2cb7:0007`, `2cb7:000b`, `8087:095a`
- **mf823** — `19d2:1244`, `19d2:1402`, `19d2:1403`, `19d2:1404`, `19d2:1405`
- **mf831** — `19d2:9994`
- **simcom** — `1e0e:9001`
- **t77w676** — `03f0:0857`, `03f0:0a57`, `1bc7:1900`, `1bc7:1901`
- **t77w968** — `1bc7:1910`, `1bc7:1911`, `413c:81d7`, `413c:81e0`
- **t99w175** — `05c6:9025`, `05c6:90d5`, `1e2d:00b3`, `1e2d:00b7`

## Карточки моделей и справочники

Для части моделей уже есть подробные описания. Остальные пока представлены только в базе.

- [Fibocom FM350 / RW350 — MediaTek, RNDIS/PCIe MBIM, GTACT, особенности eSIM и USSD](modems/fibocom-fm350.md)
- [Foxconn T99W175 / SDX55 — QMI, MBIM, QMI-over-MBIM, перечень AT-команд](modems/foxconn-t99w175.md)
- [Quectel RM520N / RM5xx — подключение по USB и PCIe, QNWPREFCFG, QNWLOCK, риски смены USB-режима](modems/quectel-rm520n.md)
- [Foxconn T77W968 / Dell DW5821e — QMI/MBIM, FCC, SLMODE/SLBAND/ULCA](modems/foxconn-t77w968.md)
- [Quectel EC25 / EP06 / EM12 — QCFG/QENG и различия поколений LTE](modems/quectel-lte-ec25-ep06-em12.md)
- [Fibocom L850 / L860 — Intel XMM, XACT, freq_lock, настройки интерфейсов в NVM](modems/fibocom-l850-l860.md)
- [Fibocom FM150 / FM160 — интерфейсы Qualcomm и ограничения команд](modems/fibocom-fm150-fm160.md)
- [Quectel RM551E-GL — применимость QNWPREFCFG и QNWLOCK, конфликты доступа к AT-порту](modems/quectel-rm551e.md)
- [Quectel RM530N-GL — семейство с mmWave и совместимостью с RM520](modems/quectel-rm530n.md)
- [Fibocom FM190W-GL — поколение SDX75](modems/fibocom-fm190w.md)
- [Fibocom FM650-CN — линейка UNISOC V510/V516](modems/fibocom-fm650.md)
- [Compal RXM-G1 / SG500M2-X / VOS5G — известные сбои, режимы подключения и меры предосторожности](modems/compal-rxm-g1.md)
- [Sierra EM9190 / EM9191 / EM9291 — известные сбои, режимы подключения и меры предосторожности](modems/sierra-em919x.md)
- [SIMCom SIM7100 / SIM7600 / SIM79xx — известные сбои, режимы подключения и меры предосторожности](modems/simcom-sim7x.md)
- [ZTE MF79 / MF286 / Tenda MF6 / OLAX — известные сбои, режимы подключения и меры предосторожности](modems/zte-mf-family.md)
- [Huawei E3372 / HiLink — известные сбои, режимы подключения и меры предосторожности](modems/huawei-hilink.md)
- [MikroTik R11e-LTE — известные сбои, режимы подключения и меры предосторожности](modems/mikrotik-r11e.md)
- [Telit LM960 / LN960 / FN990 — известные сбои, режимы подключения и меры предосторожности](modems/telit-lm-fn.md)
- [iPhone в режиме USB-модема — известные сбои, режимы подключения и меры предосторожности](modems/iphone-tether.md)
- [TD Tech MT5700M-CN](modems/tdtech-mt5700.md)
- [AT-команды по моделям](AT-COMMANDS.md)
- [Шаблоны AT-команд из QModem и других проектов](AT-REFERENCE.md)
- [Голосовые вызовы и поддержка в других проектах](VOICE.md)
- [Наблюдения из Telegram](TELEGRAM-FIELD-NOTES.md)
- [Совместимость и риски при смене USB-режима, fastboot и EDL](COMPOSITION-AND-BOOT-MODES.md)

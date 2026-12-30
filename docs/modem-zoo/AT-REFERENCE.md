# Модемный зоопарк · Справочник AT-команд

[← Модемный зоопарк](README.md) · **Русский** · [English](AT-REFERENCE.en.md)

> **Перед применением проверьте модель и прошивку.** В таблицах собраны команды из QModem и других проектов. Наличие команды в скрипте не гарантирует, что её безопасно выполнять на вашем устройстве.

В таблицах сохранены исходные команды и имена функций. Столбец «Назначение» содержит идентификатор операции для поиска в коде. Оценка риска предварительная. Даже для запросов, которые обычно только читают данные, нужна проверка на конкретном модеме.

## Команды QModem

Версия исходников QModem — `c49654efc870f53712ee8e25bf181722eb1466d9`.

В шаблонах встречаются переменные скриптов, например `$2` и `$CID`.

### generic

| Шаблон AT-команды | Функция | Назначение | Оценка риска |
|---|---|---|---|
| `AT+GTDNS=$2` | `cmd_gtdns` | data.session | риск неизвестен |
| `AT+CGACT?` | `cmd_cgact_query` | data.session | обычно только чтение |
| `AT+CGPADDR=$2` | `cmd_cgpaddr` | data.session | риск неизвестен |
| `AT+CFUN=1,1` | `cmd_cfun_soft_reboot` | modem.reset | меняет состояние |
| `AT+CPMS?` | `cmd_cpms_query` | sms.storage | обычно только чтение |
| `AT+CPMS=\"$2\",\"$3\",\"$4\"` | `cmd_cpms_set` | sms.storage | меняет состояние |
| `AT+CPMS=\"$2\",\"$3\"` | `cmd_cpms_set` | sms.storage | меняет состояние |

### quectel

| Шаблон AT-команды | Функция | Назначение | Оценка риска |
|---|---|---|---|
| `AT+QCFG="5glan"` | `cmd_qcfg_5glan_query` | vendor.raw | обычно только чтение |
| `AT+QCFG=\"5glan\",1,$2` | `cmd_qcfg_5glan_set` | vendor.raw | меняет состояние |
| `AT+CGSN` | `cmd_cgsn` | vendor.raw | обычно только чтение |
| `AT+EGMR=1,7,\"$2\"` | `cmd_egmr_set_imei` | identity.imei | меняет состояние |
| `AT+QCFG="usbnet"` | `cmd_qcfg_usbnet_query` | transport.composition | обычно только чтение |
| `AT+QCFG=\"usbnet\",$2` | `cmd_qcfg_usbnet_set` | transport.composition | меняет состояние |
| `AT+QCFG="nwscanmode"` | `cmd_qcfg_nwscanmode_query` | radio.mode | обычно только чтение |
| `AT+QCFG=\"nwscanmode\",$2` | `cmd_qcfg_nwscanmode_set` | radio.mode | меняет состояние |
| `AT+QNWPREFCFG="mode_pref"` | `cmd_qnwprefcfg_mode_pref_query` | radio.mode | обычно только чтение |
| `AT+QNWPREFCFG=\"mode_pref\",$2` | `cmd_qnwprefcfg_mode_pref_set` | radio.mode | меняет состояние |
| `AT+CBC` | `cmd_cbc` | vendor.raw | обычно только чтение |
| `AT+QTEMP` | `cmd_qtemp` | hardware.temperature | обычно только чтение |
| `AT+CGMM` | `cmd_cgmm` | identity.model | обычно только чтение |
| `AT+CGMI` | `cmd_cgmi` | identity.manufacturer | обычно только чтение |
| `ATI` | `cmd_ati` | identity.revision | обычно только чтение |
| `AT+QUIMSLOT?` | `cmd_quimslot_query` | sim.switch | обычно только чтение |
| `AT+QUIMSLOT=?` | `cmd_quimslot_list_query` | sim.switch | обычно только чтение |
| `AT+QUIMSLOT=$2` | `cmd_quimslot_set` | sim.switch | меняет состояние |
| `AT+CPIN?` | `cmd_cpin_query` | sim.status | обычно только чтение |
| `AT+COPS=3,2` | `cmd_cops_numeric` | registration.operator | обычно только чтение |
| `AT+COPS?` | `cmd_cops_query` | registration.operator | обычно только чтение |
| `AT+CNUM` | `cmd_cnum` | sim.number | обычно только чтение |
| `AT+CIMI` | `cmd_cimi` | sim.imsi | обычно только чтение |
| `AT+ICCID` | `cmd_iccid` | sim.iccid | обычно только чтение |
| `AT+CCID` | `cmd_ccid` | sim.iccid | обычно только чтение |
| `AT+QNWINFO` | `cmd_qnwinfo` | radio.serving | обычно только чтение |
| `AT+CSQ` | `cmd_csq` | radio.signal | обычно только чтение |
| `AT+QNWCFG="nr5g_ambr"` | `cmd_qnwcfg_nr5g_ambr_query` | traffic.stats | обычно только чтение |
| `AT+QNWCFG="up/down"` | `cmd_qnwcfg_updown_query` | traffic.stats | обычно только чтение |
| `AT+QNWPREFCFG=\"$2\"` | `cmd_qnwprefcfg_band_query` | radio.band | обычно только чтение |
| `AT+QNWPREFCFG=\"$2\",$3` | `cmd_qnwprefcfg_band_set` | radio.band | меняет состояние |
| `AT+QCFG=\"band\"` | `cmd_qcfg_band_query` | radio.band | обычно только чтение |
| `AT+QCFG=\"band\",0,$2,0` | `cmd_qcfg_band_reset` | radio.band | меняет состояние |
| `AT+QENG="neighbourcell"` | `cmd_qeng_neighbourcell` | cell.neighbors | риск неизвестен |
| `AT+QENG="servingcell"` | `cmd_qeng_servingcell` | cell.serving_or_lock | риск неизвестен |
| `AT+QCAINFO` | `cmd_qcainfo` | radio.serving | обычно только чтение |
| `AT+QNWLOCK=\"$2\"` | `cmd_qnwlock_query` | vendor.raw | обычно только чтение |
| `AT+QNWLOCK=\"$2\",0` | `cmd_qnwlock_unlock` | vendor.raw | меняет состояние |
| `AT+QNWLOCK=\"$2\",$3` | `cmd_qnwlock_set` | vendor.raw | меняет состояние |
| `AT+QGDCNT?` | `cmd_qgdcnt_query` | traffic.stats | обычно только чтение |
| `AT+QGDNRCNT?` | `cmd_qgdnrcnt_query` | vendor.raw | обычно только чтение |
| `AT+QAUGDCNT=$2` | `cmd_qaugdcnt_set` | traffic.stats | меняет состояние |
| `AT+QGDNRCNT=$2` | `cmd_qgdnrcnt_set` | vendor.raw | меняет состояние |
| `AT+QGDCNT=$2` | `cmd_qgdcnt_set` | traffic.stats | меняет состояние |

### fibocom

| Шаблон AT-команды | Функция | Назначение | Оценка риска |
|---|---|---|---|
| `AT+GTUSBMODE?` | `cmd_gtusbmode_query` | transport.composition | обычно только чтение |
| `AT+GTUSBMODE=$2` | `cmd_gtusbmode_set` | transport.composition | меняет состояние |
| `AT+GTACT?` | `cmd_gtact_query` | vendor.raw | обычно только чтение |
| `AT+GTACT=?` | `cmd_gtact_list_query` | vendor.raw | обычно только чтение |
| `AT+GTACT=$2` | `cmd_gtact_set` | vendor.raw | меняет состояние |
| `AT+CBC` | `cmd_cbc` | vendor.raw | обычно только чтение |
| `AT+MTSM=1,6` | `cmd_mtsm_1_6` | vendor.raw | риск неизвестен |
| `AT+GTLADC` | `cmd_gtladc` | hardware.temperature | риск неизвестен |
| `AT+GTSENRDTEMP=1` | `cmd_gtsenrdtemp` | hardware.temperature | обычно только чтение |
| `AT+MTSM=1` | `cmd_mtsm` | vendor.raw | риск неизвестен |
| `AT+CGMM?` | `cmd_cgmm` | identity.model | обычно только чтение |
| `AT+CGMI?` | `cmd_cgmi` | identity.manufacturer | обычно только чтение |
| `AT+CGMR?` | `cmd_cgmr` | identity.revision | обычно только чтение |
| `AT+GTDUALSIM?` | `cmd_gtdualsim_query` | sim.switch | обычно только чтение |
| `AT+GTDUALSIM=$2` | `cmd_gtdualsim_set` | sim.switch | меняет состояние |
| `AT+CGSN?` | `cmd_cgsn` | vendor.raw | обычно только чтение |
| `AT+CPIN?` | `cmd_cpin_query` | sim.status | обычно только чтение |
| `AT+COPS?` | `cmd_cops_query` | registration.operator | обычно только чтение |
| `AT+GTCURCAR?` | `cmd_gtcurcar_query` | radio.serving | обычно только чтение |
| `AT+CNUM` | `cmd_cnum` | sim.number | обычно только чтение |
| `AT+CIMI?` | `cmd_cimi` | sim.imsi | обычно только чтение |
| `AT+ICCID` | `cmd_iccid` | sim.iccid | обычно только чтение |
| `AT+CCID` | `cmd_ccid` | sim.iccid | обычно только чтение |
| `AT+GTSN=1,7,\"$2\"` | `cmd_gtsn_set_imei` | identity.imei | меняет состояние |
| `AT+EGMREXT=1,7,\"$2\"` | `cmd_egmrext_set_imei` | identity.imei | меняет состояние |
| `AT+LCTSN=1,7,\"$2\"` | `cmd_lctsn_set_imei` | identity.imei | меняет состояние |
| `AT+PSRAT?` | `cmd_psrat_query` | vendor.raw | обычно только чтение |
| `AT+GTSTATIS?` | `cmd_gtstatis_query` | traffic.stats | обычно только чтение |
| `AT+GTCCINFO?` | `cmd_gtccinfo_query` | radio.serving | обычно только чтение |
| `AT+GTCAINFO?` | `cmd_gtcainfo_query` | radio.serving | обычно только чтение |
| `AT+GTCELLLOCK?` | `cmd_gtcelllock_query` | cell.serving_or_lock | обычно только чтение |
| `AT+GTCELLLOCK=$2` | `cmd_gtcelllock_set` | cell.serving_or_lock | меняет состояние |
| `AT+CSQ` | `cmd_csq` | radio.signal | обычно только чтение |
| `AT+GTUSAGEREC?` | `cmd_gtusagerec_query` | traffic.stats | обычно только чтение |
| `AT+GTUSAGEREC` | `cmd_gtusagerec` | traffic.stats | риск неизвестен |

### foxconn

| Шаблон AT-команды | Функция | Назначение | Оценка риска |
|---|---|---|---|
| `ATI` | `cmd_ati` | identity.revision | обычно только чтение |
| `AT+CPIN?` | `cmd_cpin_query` | sim.status | обычно только чтение |
| `AT+COPS?` | `cmd_cops_query` | registration.operator | обычно только чтение |
| `AT+COPS=3,2` | `cmd_cops_numeric` | registration.operator | обычно только чтение |
| `AT+CNUM` | `cmd_cnum` | sim.number | обычно только чтение |
| `AT+CIMI` | `cmd_cimi` | sim.imsi | обычно только чтение |
| `AT+ICCID` | `cmd_iccid` | sim.iccid | обычно только чтение |
| `AT!PCVOLT?` | `cmd_pcvolt_query` | vendor.raw | обычно только чтение |

### sierra

| Шаблон AT-команды | Функция | Назначение | Оценка риска |
|---|---|---|---|
| `AT!ENTERCND=\"$2\"` | `cmd_entercnd` | vendor.raw | риск неизвестен |
| `AT+CGSN` | `cmd_cgsn` | vendor.raw | обычно только чтение |
| `AT+EGMR=1,7,\"$2\"` | `cmd_egmr_set_imei` | identity.imei | меняет состояние |
| `AT!USBCOMP?` | `cmd_usbcomp_query` | transport.composition | обычно только чтение |
| `AT!USBCOMP=1,4,$2` | `cmd_usbcomp_set` | transport.composition | меняет состояние |
| `AT!SELRAT=$2` | `cmd_selrat_set` | radio.mode | меняет состояние |
| `AT!UIMS?` | `cmd_uims_query` | vendor.raw | обычно только чтение |
| `AT+CPIN?` | `cmd_cpin_query` | sim.status | обычно только чтение |
| `AT+CGMM` | `cmd_cgmm` | identity.model | обычно только чтение |
| `AT+CGMI` | `cmd_cgmi` | identity.manufacturer | обычно только чтение |
| `ATI` | `cmd_ati` | identity.revision | обычно только чтение |
| `AT!GSTATUS?` | `cmd_gstatus_query` | radio.serving | обычно только чтение |
| `AT!BAND?` | `cmd_band_query` | radio.band | обычно только чтение |
| `AT!BAND=?` | `cmd_band_list_query` | radio.band | обычно только чтение |
| `AT!BAND=0F,1,\"Custom\",$2,$3` | `cmd_band_set_custom` | radio.band | меняет состояние |
| `AT!BAND=$2` | `cmd_band_reset` | radio.band | меняет состояние |
| `AT!PCVOLT?` | `cmd_pcvolt_query` | vendor.raw | обычно только чтение |
| `AT!PCTEMP?` | `cmd_pctemp_query` | hardware.temperature | обычно только чтение |

### simcom

| Шаблон AT-команды | Функция | Назначение | Оценка риска |
|---|---|---|---|
| `AT+CGSN` | `cmd_cgsn` | vendor.raw | обычно только чтение |
| `AT+SIMEI=$2` | `cmd_simei_set` | identity.imei | меняет состояние |
| `AT+CUSBCFG?` | `cmd_cusbcfg_query` | transport.composition | обычно только чтение |
| `AT+CUSBCFG=usbid,1e0e,$2` | `cmd_cusbcfg_set_usbid` | transport.composition | меняет состояние |
| `AT+CPCIEMODE?` | `cmd_cpciemode_query` | transport.composition | обычно только чтение |
| `AT$MYCONFIG?` | `cmd_myconfig_query` | vendor.raw | обычно только чтение |
| `AT+CNMP?` | `cmd_cnmp_query` | radio.mode | обычно только чтение |
| `AT+CNMP=$2` | `cmd_cnmp_set` | radio.mode | меняет состояние |
| `AT+CBC` | `cmd_cbc` | vendor.raw | обычно только чтение |
| `AT+CPMUTEMP` | `cmd_cpmutemp` | hardware.temperature | обычно только чтение |
| `AT+CGMM` | `cmd_cgmm` | identity.model | обычно только чтение |
| `AT+CGMI` | `cmd_cgmi` | identity.manufacturer | обычно только чтение |
| `AT+SIMCOMATI` | `cmd_simcomati` | identity.revision | обычно только чтение |
| `AT+SMSIMCFG?` | `cmd_smsimcfg_query` | vendor.raw | обычно только чтение |
| `AT+CPIN?` | `cmd_cpin_query` | sim.status | обычно только чтение |
| `AT+COPS?` | `cmd_cops_query` | registration.operator | обычно только чтение |
| `AT+CNUM` | `cmd_cnum` | sim.number | обычно только чтение |
| `AT+CIMI` | `cmd_cimi` | sim.imsi | обычно только чтение |
| `AT+ICCID` | `cmd_iccid` | sim.iccid | обычно только чтение |
| `AT+CPSI?` | `cmd_cpsi_query` | radio.serving | обычно только чтение |
| `AT+CSYSSEL=\"$2\"` | `cmd_csyssel_query` | radio.mode | обычно только чтение |
| `AT+CSYSSEL=\"$2\",$3` | `cmd_csyssel_set` | radio.mode | меняет состояние |
| `AT+CNBP?` | `cmd_cnbp_query` | vendor.raw | обычно только чтение |
| `AT+CNBP=$2` | `cmd_cnbp_set` | vendor.raw | меняет состояние |
| `AT+CCELLCFG?` | `cmd_ccellcfg_query` | cell.serving_or_lock | обычно только чтение |
| `AT+C5GCELLCFG?` | `cmd_c5gcellcfg_query` | cell.serving_or_lock | обычно только чтение |
| `AT+CCELLCFG=0` | `cmd_ccellcfg_unlock` | cell.serving_or_lock | меняет состояние |
| `AT+C5GCELLCFG="unlock"` | `cmd_c5gcellcfg_unlock` | cell.serving_or_lock | меняет состояние |
| `AT+CCELLCFG=1,$2,$3;+CNMP=38` | `cmd_ccellcfg_lock` | cell.serving_or_lock | меняет состояние |
| `AT+C5GCELLCFG=\"pci\",$2,$3,$4,$5;+CNMP=71` | `cmd_c5gcellcfg_lock` | cell.serving_or_lock | меняет состояние |
| `AT+CNWSEARCH=\"$2\"` | `cmd_cnwsearch_query` | vendor.raw | обычно только чтение |
| `AT+CNWSEARCH=\"$2\",$3` | `cmd_cnwsearch_scan` | vendor.raw | риск неизвестен |
| `AT+CNWINFO?` | `cmd_cnwinfo_query` | radio.serving | обычно только чтение |

### huawei

| Шаблон AT-команды | Функция | Назначение | Оценка риска |
|---|---|---|---|
| `AT+CGSN` | `cmd_cgsn` | vendor.raw | обычно только чтение |
| `AT^SETMODE?` | `cmd_setmode_query` | radio.mode | меняет состояние |
| `AT^SETMODE=$2` | `cmd_setmode_set` | radio.mode | меняет состояние |
| `AT^SYSCFGEX?` | `cmd_syscfgex_query` | radio.mode | обычно только чтение |
| `AT^SYSCFGEX=\"$2\",40000000,1,2,40000000,,` | `cmd_syscfgex_set` | radio.mode | меняет состояние |
| `AT+CPIN?` | `cmd_cpin_query` | sim.status | обычно только чтение |
| `AT+CNUM` | `cmd_cnum` | sim.number | обычно только чтение |
| `AT+CIMI` | `cmd_cimi` | sim.imsi | обычно только чтение |
| `AT+CGMM` | `cmd_cgmm` | identity.model | обычно только чтение |
| `AT+CGMI` | `cmd_cgmi` | identity.manufacturer | обычно только чтение |
| `ATI` | `cmd_ati` | identity.revision | обычно только чтение |
| `AT^MONSC` | `cmd_monsc` | vendor.raw | риск неизвестен |
| `AT^CSERSSI?` | `cmd_cserssi_query` | vendor.raw | обычно только чтение |
| `AT^HFREQINFO?` | `cmd_hfreqinfo_query` | vendor.raw | обычно только чтение |
| `AT!BAND?` | `cmd_band_query` | radio.band | обычно только чтение |
| `AT!BAND=?` | `cmd_band_list_query` | radio.band | обычно только чтение |
| `AT!BAND=0F,1,\"Custom\",$2,$3` | `cmd_band_set_custom` | radio.band | меняет состояние |
| `AT!BAND=$2` | `cmd_band_reset` | radio.band | меняет состояние |
| `AT^CHIPTEMP?` | `cmd_chiptemp_query` | hardware.temperature | обычно только чтение |
| `AT^SIMSWITCH=$2` | `cmd_simswitch_set` | vendor.raw | меняет состояние |
| `AT^SCICHG=$2,$3` | `cmd_scichg` | vendor.raw | риск неизвестен |

### meig

| Шаблон AT-команды | Функция | Назначение | Оценка риска |
|---|---|---|---|
| `AT+CGSN` | `cmd_cgsn` | vendor.raw | обычно только чтение |
| `AT+LCTSN=1,7,\"$2\"` | `cmd_lctsn_set_imei` | identity.imei | меняет состояние |
| `AT+SER?` | `cmd_ser_query` | transport.composition | обычно только чтение |
| `AT+SER=$2,1` | `cmd_ser_set` | transport.composition | меняет состояние |
| `AT^SYSCFGEX?` | `cmd_syscfgex_query` | radio.mode | обычно только чтение |
| `AT^SYSCFGEX=\"$2\",all,0,2,all,all,all,all,1` | `cmd_syscfgex_set` | radio.mode | меняет состояние |
| `AT+TEMP` | `cmd_temp` | hardware.temperature | обычно только чтение |
| `AT+CGMM` | `cmd_cgmm` | identity.model | обычно только чтение |
| `AT+CGMI` | `cmd_cgmi` | identity.manufacturer | обычно только чтение |
| `AT+CGMR` | `cmd_cgmr` | identity.revision | обычно только чтение |
| `AT^SIMSLOT?` | `cmd_sims_slot_query` | sim.switch | обычно только чтение |
| `AT+CPIN?` | `cmd_cpin_query` | sim.status | обычно только чтение |
| `AT+COPS?` | `cmd_cops_query` | registration.operator | обычно только чтение |
| `AT+CNUM` | `cmd_cnum` | sim.number | обычно только чтение |
| `AT+CIMI` | `cmd_cimi` | sim.imsi | обычно только чтение |
| `AT+ICCID` | `cmd_iccid` | sim.iccid | обычно только чтение |
| `AT^SYSINFOEX` | `cmd_sysinfoex` | vendor.raw | обычно только чтение |
| `AT+CSQ` | `cmd_csq` | radio.signal | обычно только чтение |
| `AT^DSAMBR=$2` | `cmd_dsambr` | traffic.stats | риск неизвестен |
| `AT^DSFLOWQRY` | `cmd_dsflowqry` | traffic.stats | риск неизвестен |
| `AT^CELLINFO=$2` | `cmd_cellinfo` | cell.serving_or_lock | обычно только чтение |

### telit

| Шаблон AT-команды | Функция | Назначение | Оценка риска |
|---|---|---|---|
| `AT#USBCFG?` | `cmd_usbcfg_query` | transport.composition | обычно только чтение |
| `AT#USBCFG=$2` | `cmd_usbcfg_set` | transport.composition | меняет состояние |
| `AT+WS46?` | `cmd_ws46_query` | radio.mode | обычно только чтение |
| `AT+WS46=$2` | `cmd_ws46_set` | radio.mode | меняет состояние |
| `AT#CBC` | `cmd_cbc` | vendor.raw | обычно только чтение |
| `AT#TEMPSENS=2` | `cmd_tempsens` | hardware.temperature | обычно только чтение |
| `AT+CGMM` | `cmd_cgmm` | identity.model | обычно только чтение |
| `AT+CGMI` | `cmd_cgmi` | identity.manufacturer | обычно только чтение |
| `AT+CGMR` | `cmd_cgmr` | identity.revision | обычно только чтение |
| `AT#QSS?` | `cmd_qss_query` | vendor.raw | обычно только чтение |
| `AT+CGSN` | `cmd_cgsn` | vendor.raw | обычно только чтение |
| `AT+CPIN?` | `cmd_cpin_query` | sim.status | обычно только чтение |
| `AT+COPS?` | `cmd_cops_query` | registration.operator | обычно только чтение |
| `AT+CIMI` | `cmd_cimi` | sim.imsi | обычно только чтение |
| `AT+ICCID` | `cmd_iccid` | sim.iccid | обычно только чтение |
| `AT#CAMETRICS=1;#CAMETRICS?` | `cmd_cametrics` | vendor.raw | риск неизвестен |
| `AT#CQI` | `cmd_cqi` | vendor.raw | риск неизвестен |
| `AT#BND?` | `cmd_bnd_query` | vendor.raw | обычно только чтение |
| `AT#BND=?` | `cmd_bnd_list_query` | vendor.raw | обычно только чтение |
| `AT#BND=0,22,$2` | `cmd_bnd_set` | vendor.raw | меняет состояние |
| `AT#CAINFOEXT?` | `cmd_cainfoext_query` | radio.serving | обычно только чтение |

### neoway

| Шаблон AT-команды | Функция | Назначение | Оценка риска |
|---|---|---|---|
| `AT+CGSN` | `cmd_cgsn` | vendor.raw | обычно только чтение |
| `AT+SPIMEI=0,\"$2\"` | `cmd_spimei_set` | identity.imei | меняет состояние |
| `AT$MYSYSINFO` | `cmd_mysysinfo_query` | radio.mode | обычно только чтение |
| `AT+CGMM` | `cmd_cgmm` | identity.model | обычно только чтение |
| `AT+CGMI` | `cmd_cgmi` | identity.manufacturer | обычно только чтение |
| `ATI` | `cmd_ati` | identity.revision | обычно только чтение |
| `AT+SIMCROSS?` | `cmd_simcross_query` | vendor.raw | обычно только чтение |
| `AT+CPIN?` | `cmd_cpin_query` | sim.status | обычно только чтение |
| `AT+COPS?` | `cmd_cops_query` | registration.operator | обычно только чтение |
| `AT+CNUM` | `cmd_cnum` | sim.number | обычно только чтение |
| `AT+CIMI` | `cmd_cimi` | sim.imsi | обычно только чтение |
| `AT$MYCCID` | `cmd_myccid` | sim.iccid | обычно только чтение |
| `AT+CSQ` | `cmd_csq` | radio.signal | обычно только чтение |
| `AT+C5GQOSRDP` | `cmd_c5gqosrdp` | vendor.raw | риск неизвестен |
| `AT+NWSETBAND?` | `cmd_nwsetband_query` | radio.band | обычно только чтение |
| `AT+NWSETBAND=?` | `cmd_nwsetband_list_query` | radio.band | обычно только чтение |
| `AT+NWSETBAND=0` | `cmd_nwsetband_reset` | radio.band | меняет состояние |
| `AT+NWSETBAND=$2,$3$4` | `cmd_nwsetband_set` | radio.band | меняет состояние |
| `AT+NETDMSGEX` | `cmd_netdmsgex` | vendor.raw | риск неизвестен |

### thales

| Шаблон AT-команды | Функция | Назначение | Оценка риска |
|---|---|---|---|
| `ATI` | `cmd_ati` | identity.revision | обычно только чтение |
| `AT+CGMM` | `cmd_cgmm` | identity.model | обычно только чтение |
| `AT+CGMI` | `cmd_cgmi` | identity.manufacturer | обычно только чтение |
| `AT+CGSN` | `cmd_cgsn` | vendor.raw | обычно только чтение |
| `AT+CPIN?` | `cmd_cpin_query` | sim.status | обычно только чтение |
| `AT+COPS=3,2` | `cmd_cops_numeric` | registration.operator | обычно только чтение |
| `AT+COPS?` | `cmd_cops_query` | registration.operator | обычно только чтение |
| `AT+CNUM` | `cmd_cnum` | sim.number | обычно только чтение |
| `AT+CIMI` | `cmd_cimi` | sim.imsi | обычно только чтение |
| `AT+ICCID` | `cmd_iccid` | sim.iccid | обычно только чтение |
| `AT+SETCONFIG?` | `cmd_setconfig_query` | vendor.raw | меняет состояние |
| `AT+SETCONFIG=$2` | `cmd_setconfig_set` | vendor.raw | меняет состояние |
| `AT+MODESWITCH?` | `cmd_modeswitch_query` | transport.composition | меняет состояние |
| `AT+MODESWITCH=$2` | `cmd_modeswitch_set` | transport.composition | меняет состояние |
| `AT^SLMODE?` | `cmd_slmode_query` | vendor.raw | обычно только чтение |
| `AT^SLMODE=1,$2` | `cmd_slmode_set` | vendor.raw | меняет состояние |
| `AT+SWITCH_SLOT?` | `cmd_switch_slot_query` | sim.switch | меняет состояние |
| `AT+SWITCH_SLOT=$2` | `cmd_switch_slot_set` | sim.switch | меняет состояние |
| `AT+BAND_PREF?` | `cmd_band_pref_query` | radio.band | обычно только чтение |
| `AT+BAND_PREF=$2,2,$3` | `cmd_band_pref_lock` | radio.band | меняет состояние |
| `AT^TEMP?` | `cmd_temp_query` | hardware.temperature | обычно только чтение |
| `AT^DEBUG?` | `cmd_debug_query` | vendor.raw | обычно только чтение |
| `AT+RESET` | `cmd_reset` | modem.reset | меняет состояние |

### gosuncn

| Шаблон AT-команды | Функция | Назначение | Оценка риска |
|---|---|---|---|
| `AT+CGSN` | `cmd_cgsn` | vendor.raw | обычно только чтение |
| `AT+EGMR=1,7,\"$2\"` | `cmd_egmr_set_imei` | identity.imei | меняет состояние |
| `AT+ZSWITCH?` | `cmd_zswitch_query` | vendor.raw | меняет состояние |
| `AT+ZSWITCH=$2` | `cmd_zswitch_set` | vendor.raw | меняет состояние |
| `AT+ZSNT?` | `cmd_zsnt_query` | radio.mode | обычно только чтение |
| `AT+ZSNT=$2` | `cmd_zsnt_set` | radio.mode | меняет состояние |
| `AT+ZSNT=0,0,0` | `cmd_zsnt_reset` | radio.mode | меняет состояние |
| `AT+ZPAS?` | `cmd_zpas_query` | radio.serving | обычно только чтение |
| `AT+C5GREG?` | `cmd_c5greg_query` | vendor.raw | обычно только чтение |
| `AT+MTSM=1` | `cmd_mtsm` | vendor.raw | риск неизвестен |
| `AT+ZBAND?` | `cmd_zband_query` | radio.band | обычно только чтение |
| `AT+ZBAND=?` | `cmd_zband_list_query_lte` | radio.band | обычно только чтение |
| `AT+ZBAND=all,all,all,all` | `cmd_zband_reset_all_lte` | radio.band | меняет состояние |
| `AT+ZBAND=0` | `cmd_zband_reset_all_qualcomm` | radio.band | меняет состояние |
| `AT+ZBAND=all,all,all,$2` | `cmd_zband_set_lte` | radio.band | меняет состояние |
| `AT+ZBAND=$2,$3,$4` | `cmd_zband_set_qualcomm` | radio.band | меняет состояние |
| `AT+ZLOCKCELL?` | `cmd_zlockcell_query` | cell.serving_or_lock | обычно только чтение |
| `AT+ZLOCKCELL=1,1,$2,$3` | `cmd_zlockcell_set_lte` | cell.serving_or_lock | меняет состояние |
| `AT+ZLOCKCELL=1,2,$2,$3,$4,$5` | `cmd_zlockcell_set_nr` | cell.serving_or_lock | меняет состояние |
| `AT+ZLOCKCELL=0` | `cmd_zlockcell_unlock` | cell.serving_or_lock | меняет состояние |
| `AT+CPIN?` | `cmd_cpin_query` | sim.status | обычно только чтение |
| `AT+COPS=3,2` | `cmd_cops_numeric` | registration.operator | обычно только чтение |
| `AT+COPS?` | `cmd_cops_query` | registration.operator | обычно только чтение |
| `AT+CNUM` | `cmd_cnum` | sim.number | обычно только чтение |
| `AT+CIMI` | `cmd_cimi` | sim.imsi | обычно только чтение |
| `AT+ICCID` | `cmd_iccid` | sim.iccid | обычно только чтение |
| `AT+CGMM` | `cmd_cgmm` | identity.model | обычно только чтение |
| `AT+CGMI` | `cmd_cgmi` | identity.manufacturer | обычно только чтение |
| `AT+CGMR` | `cmd_cgmr` | identity.revision | обычно только чтение |
| `AT+CSQ` | `cmd_csq` | radio.signal | обычно только чтение |
| `AT+ZCELLINFO?` | `cmd_zcellinfo_query` | cell.serving_or_lock | обычно только чтение |
| `AT+CESQ` | `cmd_cesq` | radio.signal | риск неизвестен |

## Команды из сторонних скриптов

Версия исходников — `cc041cb09336b4e85f6b4fba4b75f0d604e1ecc3`.

Команды сгруппированы по файлам, в которых они встречались. Порядок в таблице не задаёт последовательность выполнения.

### Common / identity / signal

#### `…/fibocomdata.sh`

| Шаблон AT-команды | Оценка риска |
|---|---|
| `AT+COPN` | риск неизвестен |
| `AT+GTZONERDMAXTEMP=1` | риск неизвестен |

#### `…/fibocomdata350.sh`

| Шаблон AT-команды | Оценка риска |
|---|---|
| `AT+COPN` | риск неизвестен |

#### `…/gettype.sh`

| Шаблон AT-команды | Оценка риска |
|---|---|
| `AT+CASIMS=1` | меняет состояние или влияет на сеанс |
| `AT+CASIMS?` | обычно только чтение |
| `AT+CCID` | риск неизвестен |
| `AT+CGDCONT?` | обычно только чтение |
| `AT+CGMI` | обычно только чтение |
| `AT+CGMM` | обычно только чтение |
| `AT+CGSN` | обычно только чтение |
| `AT+CIMI` | обычно только чтение |
| `AT+CRSM=176,12258,0,0,10` | риск неизвестен |
| `AT+CRSM=176,28423,0,0,9` | риск неизвестен |
| `AT+CTZU=1` | меняет состояние или влияет на сеанс |
| `AT+QCFG=\"ims/ut\"` | риск неизвестен |
| `AT+QCFG=\"ims/ut\",1,1,1` | меняет состояние или влияет на сеанс |
| `AT+QCFG=\"ims\"` | риск неизвестен |
| `AT+QCFG=\"ims\",1` | меняет состояние или влияет на сеанс |
| `AT+QLWCFG=\"startup\"` | риск неизвестен |
| `AT+QLWCFG=\"startup\",0` | риск неизвестен |
| `AT+QNVFR=\"/nv/item_files/modem/mmode/sms_domain_pref\"` | риск неизвестен |
| `AT+QNVFW=\"/nv/item_files/modem/mmode/sms_domain_pref\",01` | меняет состояние или влияет на сеанс |
| `ATE1` | риск неизвестен |
| `ATI5` | обычно только чтение |
| `AT\$QCPBMPREF=1` | риск неизвестен |
| `AT\$QCPBMPREF?` | обычно только чтение |
| `AT\$QCPDPIMSCFGE=2,1` | риск неизвестен |
| `AT\$QCPDPIMSCFGE?` | обычно только чтение |

#### `…/lockchk.sh`

| Шаблон AT-команды | Оценка риска |
|---|---|
| `AT+COPS=$LOCK,2,\"$MCC$MNC\"` | меняет состояние или влияет на сеанс |
| `AT+COPS=$LOCK,2,\"$MCC$MNC\",0` | меняет состояние или влияет на сеанс |
| `AT+COPS=$LOCK,2,\"$MCC$MNC\",12` | меняет состояние или влияет на сеанс |
| `AT+COPS=$LOCK,2,\"$MCC$MNC\",13` | меняет состояние или влияет на сеанс |
| `AT+COPS=$LOCK,2,\"$MCC$MNC\",2` | меняет состояние или влияет на сеанс |
| `AT+COPS=$LOCK,2,\"$MCC$MNC\",7` | меняет состояние или влияет на сеанс |
| `AT+COPS=0` | меняет состояние или влияет на сеанс |
| `AT+COPS=0,,,0` | меняет состояние или влияет на сеанс |
| `AT+COPS=0,,,12` | меняет состояние или влияет на сеанс |
| `AT+COPS=0,,,13` | меняет состояние или влияет на сеанс |
| `AT+COPS=0,,,2` | меняет состояние или влияет на сеанс |
| `AT+COPS=0,,,7` | меняет состояние или влияет на сеанс |
| `AT+COPS=3,2;+COPS?` | обычно только чтение |

#### `…/phone.sh`

| Шаблон AT-команды | Оценка риска |
|---|---|
| `AT+CNUM` | обычно только чтение |
| `AT+CPBS=\"ON\";+CPBS?` | обычно только чтение |
| `AT+CPBW=1,\"$PHONE\",$TON,\"$NAME\"` | риск неизвестен |

#### `…/ubloxdata.sh`

| Шаблон AT-команды | Оценка риска |
|---|---|
| `AT+UCGED=2` | риск неизвестен |

#### `…/celldata.sh`

| Шаблон AT-команды | Оценка риска |
|---|---|
| `AT+COPS=0,0;+COPS? $cps` | меняет состояние или влияет на сеанс |

### Connect / LuCI control

#### `…/bandmask`

| Шаблон AT-команды | Оценка риска |
|---|---|
| `AT!ENTERCND="A710";!BAND?` | обычно только чтение |
| `AT!ENTERCND="AWRONG"` | риск неизвестен |
| `AT#BND=?` | обычно только чтение |
| `AT#BND?` | обычно только чтение |
| `AT+CGMM` | обычно только чтение |
| `AT+GTACT=?` | обычно только чтение |
| `AT+GTACT?` | обычно только чтение |
| `AT+QCFG="band"` | риск неизвестен |
| `AT+QNWPREFCFG="lte_band"` | меняет состояние или влияет на сеанс |
| `AT+QNWPREFCFG="nr5g_band"` | меняет состояние или влияет на сеанс |
| `AT+QNWPREFCFG="nsa_nr5g_band"` | меняет состояние или влияет на сеанс |
| `AT+XACT?` | обычно только чтение |
| `AT^SLBAND?` | обычно только чтение |

#### `…/create_connect.sh`

| Шаблон AT-команды | Оценка риска |
|---|---|
| `AT+CEREG?;+CREG?` | обычно только чтение |
| `AT+CFUN=$CFUNOFF` | меняет состояние или влияет на сеанс |
| `AT+CFUN=1` | меняет состояние или влияет на сеанс |
| `AT+CFUN=1,1` | меняет состояние или влияет на сеанс |
| `AT+CGACT=0,$CID` | риск неизвестен |
| `AT+CGACT=1,$CID` | риск неизвестен |
| `AT+CGATT=0` | риск неизвестен |
| `AT+CGCONTRDP=$CID` | риск неизвестен |
| `AT+CGDATA=\"M-RAW_IP\",$CID` | риск неизвестен |
| `AT+CGDCONT=$CID,\"$IPVAR\",\"$NAPN\"` | меняет состояние или влияет на сеанс |
| `AT+CGDCONT=0` | меняет состояние или влияет на сеанс |
| `AT+CGDCONT=0,\"IP\"` | меняет состояние или влияет на сеанс |
| `AT+CGDCONT=2,\"$IPVAR\",\"ims\"` | меняет состояние или влияет на сеанс |
| `AT+CGDCONT=?` | обычно только чтение |
| `AT+CGDCONT?;+CFUN?` | обычно только чтение |
| `AT+CGPIAF=1,0,0,0;+XDNS=$CID,1;+XDNS=$CID,2` | риск неизвестен |
| `AT+CNMI=0,0,0,0,0` | риск неизвестен |
| `AT+CNMI?` | обычно только чтение |
| `AT+COPS=?` | обычно только чтение |
| `AT+QCFG="usbnet",1` | меняет состояние или влияет на сеанс |
| `AT+QINDCFG=\"all\"` | риск неизвестен |
| `AT+QINDCFG=\"all\",0,1` | риск неизвестен |
| `AT+QINDCFG=\"all\",1` | риск неизвестен |
| `AT+QINDCFG=\"smsincoming\"` | риск неизвестен |
| `AT+QINDCFG=\"smsincoming\",0,1` | риск неизвестен |
| `AT+XDATACHANNEL=1,1,\"/USBCDC/2\",\"/USBHS/NCM/0\",2,$CID` | риск неизвестен |
| `AT^MODE=0` | риск неизвестен |
| `AT^USSDMODE=0` | риск неизвестен |

#### `…/create_hostless.sh`

| Шаблон AT-команды | Оценка риска |
|---|---|
| `AT+CEREG?` | обычно только чтение |
| `AT+CFUN=$CFUNOFF` | меняет состояние или влияет на сеанс |
| `AT+CFUN=1` | меняет состояние или влияет на сеанс |
| `AT+CGACT=0` | риск неизвестен |
| `AT+CGACT=1,1` | риск неизвестен |
| `AT+CGATT=1` | риск неизвестен |
| `AT+CGAUTH=0,$NAUTH` | риск неизвестен |
| `AT+CGAUTH=0,$NAUTH,\"$NUSER\",\"$NPASS\"` | риск неизвестен |
| `AT+CGAUTH=1,$NAUTH` | риск неизвестен |
| `AT+CGAUTH=1,$NAUTH,\"$NUSER\",\"$NPASS\"` | риск неизвестен |
| `AT+CGCONTRDP=1` | риск неизвестен |
| `AT+CGDCONT=$CID,\"$IPVAR\",\"$NAPN\",,0,0,1` | меняет состояние или влияет на сеанс |
| `AT+CGDCONT=0,\"$IPVAR\",\"$NAPN\"` | меняет состояние или влияет на сеанс |
| `AT+CGDCONT=1,"IP","` | меняет состояние или влияет на сеанс |
| `AT+CGDCONT=1,"IP","'$NAPN'",,0,0,0,0,0,0,0` | меняет состояние или влияет на сеанс |
| `AT+CGDCONT=1,\"$IPVAR\",\"$NAPN\"` | меняет состояние или влияет на сеанс |
| `AT+CGDCONT=2,\"$IPVAR\",\"ims\"` | меняет состояние или влияет на сеанс |
| `AT+CGDCONT=?` | обычно только чтение |
| `AT+CGDCONT?;+CFUN?` | обычно только чтение |
| `AT+CGPADDR=0` | риск неизвестен |
| `AT+CGPADDR=1` | риск неизвестен |
| `AT+CGPIAF=1,0,0,0` | риск неизвестен |
| `AT+CGPIAF=1,0,0,0;+CGDCONT=1` | меняет состояние или влияет на сеанс |
| `AT+CGPIAF=1,1,1,0;+CGPADDR` | риск неизвестен |
| `AT+CNMI=0,0,0,0,0` | риск неизвестен |
| `AT+CNMI?` | обычно только чтение |
| `AT+COPS=0` | меняет состояние или влияет на сеанс |
| `AT+COPS=2;+COPS=3,0` | меняет состояние или влияет на сеанс |
| `AT+CREG=0;+CGREG=0;+CEREG=0;+C5GREG=3;+CGEREP=2,1` | риск неизвестен |
| `AT+EIAAPN=\"$NAPN\",0,\"$IPVAR\",\"$IPVAR\",$NAUTH,\"$NUSER\",\"$NPASS\"` | риск неизвестен |
| `AT+GTRAT=17` | риск неизвестен |
| `AT+QICSGP=$CID,$IPN,\"$NAPN\"` | риск неизвестен |
| `AT+QINDCFG=\"all\"` | риск неизвестен |
| `AT+QINDCFG=\"all\",0,1` | риск неизвестен |
| `AT+QINDCFG=\"all\",1` | риск неизвестен |
| `AT+QINDCFG=\"smsincoming\"` | риск неизвестен |
| `AT+QINDCFG=\"smsincoming\",0,1` | риск неизвестен |
| `AT+QMAP=\"WWAN\"` | риск неизвестен |
| `AT+QNETDEVCTL=2,$CID,1` | риск неизвестен |
| `AT+XACT=4,2` | риск неизвестен |
| `AT\$ECMCALL=1` | риск неизвестен |

#### `…/disconnect.sh`

| Шаблон AT-команды | Оценка риска |
|---|---|
| `AT+CFUN=0` | меняет состояние или влияет на сеанс |

#### `…/preconnect.sh`

| Шаблон AT-команды | Оценка риска |
|---|---|
| `AT+GPS=1` | риск неизвестен |
| `AT+GPS?` | обычно только чтение |

#### `…/celltype.sh`

| Шаблон AT-команды | Оценка риска |
|---|---|
| `AT!SELRAT?` | обычно только чтение |
| `AT+CGMM` | обычно только чтение |
| `AT+CNMP?` | обычно только чтение |
| `AT+GTACT?` | обычно только чтение |
| `AT+GTRAT?` | обычно только чтение |
| `AT+MODODR?` | обычно только чтение |
| `AT+QCFG=\"nwscanmode\"` | риск неизвестен |
| `AT+QNWPREFCFG=\"mode_pref\"` | меняет состояние или влияет на сеанс |
| `AT+URAT?` | обычно только чтение |
| `AT+XACT?` | обычно только чтение |
| `AT+ZSNT?` | обычно только чтение |
| `AT^QCNCFG?` | обычно только чтение |
| `AT^SLMODE?` | обычно только чтение |
| `AT^SYSCFG?` | обычно только чтение |
| `AT^SYSCFGEX?` | обычно только чтение |
| `AT^SYSCONFIG?` | обычно только чтение |

#### `…/lock.sh`

| Шаблон AT-команды | Оценка риска |
|---|---|
| `AT` | риск неизвестен |
| `AT!BAND=00;!BAND=11` | меняет состояние или влияет на сеанс |
| `AT!BAND=11,"Test",0,` | меняет состояние или влияет на сеанс |
| `AT!BAND=11,1,\"Test\",1,$m64,$m32` | меняет состояние или влияет на сеанс |
| `AT!BAND=11,1,\"Test\",3,$m64,$m32` | меняет состояние или влияет на сеанс |
| `AT!BAND=11,1,\"Test\",4,$m64,$m32` | меняет состояние или влияет на сеанс |
| `AT!BAND=11,\"Test\",0,$mask64,0` | меняет состояние или влияет на сеанс |
| `AT!ENTERCND="A710"` | риск неизвестен |
| `AT!ENTERCND="AWRONG"` | риск неизвестен |
| `AT+` | риск неизвестен |
| `AT+""$COMM"="$L1$lte$lst` | риск неизвестен |
| `AT+CFUN=1,1` | меняет состояние или влияет на сеанс |
| `AT+QCFG="band",0,` | меняет состояние или влияет на сеанс |
| `AT+QNWPREFCFG="lte_band",` | меняет состояние или влияет на сеанс |
| `AT+QNWPREFCFG="nr5g_band",` | меняет состояние или влияет на сеанс |
| `AT+QNWPREFCFG="nsa_nr5g_band",` | меняет состояние или влияет на сеанс |
| `AT^BAND_PREF` | риск неизвестен |
| `AT^BAND_PREF=LTE,` | риск неизвестен |
| `AT^BAND_PREF=LTE,""$lst` | риск неизвестен |
| `AT^BAND_PREF=NR5G,` | риск неизвестен |
| `AT^BAND_PREF=NR5G,""$lst` | риск неизвестен |
| `AT^SLBAND=LTE,2,` | меняет состояние или влияет на сеанс |
| `AT^SLBAND=LTE,2,""$lst` | меняет состояние или влияет на сеанс |

#### `…/mask.sh`

| Шаблон AT-команды | Оценка риска |
|---|---|
| `AT+CGMM` | обычно только чтение |
| `AT+GMR` | риск неизвестен |
| `ATI` | обычно только чтение |

#### `…/modechge.sh`

| Шаблон AT-команды | Оценка риска |
|---|---|
| `AT!SELRAT=0` | риск неизвестен |
| `AT!SELRAT=1` | риск неизвестен |
| `AT!SELRAT=2` | риск неизвестен |
| `AT!SELRAT=6` | риск неизвестен |
| `AT+CFUN=4;+URAT=0;+CFUN=1,1` | меняет состояние или влияет на сеанс |
| `AT+CFUN=4;+URAT=2;+CFUN=1,1` | меняет состояние или влияет на сеанс |
| `AT+CFUN=4;+URAT=4,0;+CFUN=1,1` | меняет состояние или влияет на сеанс |
| `AT+CFUN=4;+URAT=4,2;+CFUN=1,1` | меняет состояние или влияет на сеанс |
| `AT+CFUN=4;+URAT=4,3;+CFUN=1,1` | меняет состояние или влияет на сеанс |
| `AT+CGMM` | обычно только чтение |
| `AT+CNMP=109` | риск неизвестен |
| `AT+CNMP=13` | риск неизвестен |
| `AT+CNMP=14` | риск неизвестен |
| `AT+CNMP=2` | риск неизвестен |
| `AT+CNMP=38` | риск неизвестен |
| `AT+CNMP=71` | риск неизвестен |
| `AT+GTACT=10,6,6,` | риск неизвестен |
| `AT+GTACT=14,6,6,` | риск неизвестен |
| `AT+GTACT=17,6,6,` | риск неизвестен |
| `AT+GTACT=2,3,3,` | риск неизвестен |
| `AT+GTACT?` | обычно только чтение |
| `AT+GTRAT=10` | риск неизвестен |
| `AT+GTRAT=10,6,6,` | риск неизвестен |
| `AT+GTRAT=14` | риск неизвестен |
| `AT+GTRAT=17` | риск неизвестен |
| `AT+GTRAT=3` | риск неизвестен |
| `AT+MODODR=1` | риск неизвестен |
| `AT+MODODR=2` | риск неизвестен |
| `AT+MODODR=3` | риск неизвестен |
| `AT+MODODR=5` | риск неизвестен |
| `AT+QCFG=\"nwscanmode\",0` | меняет состояние или влияет на сеанс |
| `AT+QCFG=\"nwscanmode\",1` | меняет состояние или влияет на сеанс |
| `AT+QCFG=\"nwscanmode\",2` | меняет состояние или влияет на сеанс |
| `AT+QCFG=\"nwscanmode\",3` | меняет состояние или влияет на сеанс |
| `AT+QNWPREFCFG=\"mode_pref\",AUTO` | меняет состояние или влияет на сеанс |
| `AT+QNWPREFCFG=\"mode_pref\",LTE` | меняет состояние или влияет на сеанс |
| `AT+QNWPREFCFG=\"mode_pref\",LTE:NR5G` | меняет состояние или влияет на сеанс |
| `AT+QNWPREFCFG=\"mode_pref\",NR5G` | меняет состояние или влияет на сеанс |
| `AT+QNWPREFCFG=\"mode_pref\",WCDMA` | меняет состояние или влияет на сеанс |
| `AT+XACT=1` | риск неизвестен |
| `AT+XACT=2` | риск неизвестен |
| `AT+XACT=4,1` | риск неизвестен |
| `AT+XACT=4,2` | риск неизвестен |
| `AT+ZSNT=0,0,0` | риск неизвестен |
| `AT+ZSNT=0,0,1` | риск неизвестен |
| `AT+ZSNT=0,0,2` | риск неизвестен |
| `AT+ZSNT=0,0,6` | риск неизвестен |
| `AT+ZSNT=1,0,0` | риск неизвестен |
| `AT+ZSNT=2,0,0` | риск неизвестен |
| `AT+ZSNT=6,0,0` | риск неизвестен |
| `AT^QCNCFG=00` | риск неизвестен |
| `AT^QCNCFG=02` | риск неизвестен |
| `AT^QCNCFG=03` | риск неизвестен |
| `AT^SLMODE=1,4` | риск неизвестен |
| `AT^SLMODE=1,6` | риск неизвестен |
| `AT^SYSCFG=13,1,40000000,2,4` | риск неизвестен |
| `AT^SYSCFG=14,2,40000000,2,4` | риск неизвестен |
| `AT^SYSCFG=2,0,40000000,2,4` | риск неизвестен |
| `AT^SYSCFG=2,1,40000000,2,4` | риск неизвестен |
| `AT^SYSCFG=2,2,40000000,2,4` | риск неизвестен |
| `AT^SYSCFGEX=\"00\"` | риск неизвестен |
| `AT^SYSCFGEX=\"00\",40000000,2,4,40000000,,` | риск неизвестен |
| `AT^SYSCFGEX=\"010203\",40000000,2,4,40000000,,` | риск неизвестен |
| `AT^SYSCFGEX=\"01\",40000000,2,4,40000000,,` | риск неизвестен |
| `AT^SYSCFGEX=\"020301\",40000000,2,4,40000000,,` | риск неизвестен |
| `AT^SYSCFGEX=\"020304\"` | риск неизвестен |
| `AT^SYSCFGEX=\"02\"` | риск неизвестен |
| `AT^SYSCFGEX=\"02\",40000000,2,4,40000000,,` | риск неизвестен |
| `AT^SYSCFGEX=\"030201\",40000000,2,4,40000000,,` | риск неизвестен |
| `AT^SYSCFGEX=\"030402\"` | риск неизвестен |
| `AT^SYSCFGEX=\"03\"` | риск неизвестен |
| `AT^SYSCFGEX=\"03\",40000000,2,4,40000000,,` | риск неизвестен |
| `AT^SYSCFGEX=\"0403\"` | риск неизвестен |
| `AT^SYSCFGEX=\"04\"` | риск неизвестен |

#### `…/protochnge.sh`

| Шаблон AT-команды | Оценка риска |
|---|---|
| `AT!ENTERCND="A710"` | риск неизвестен |
| `AT!ENTERCND="AWRONG"` | риск неизвестен |
| `AT!USBCOMP=1,3,1009` | риск неизвестен |
| `AT+QCFG="usbnet",0` | меняет состояние или влияет на сеанс |
| `AT+QCFG="usbnet",1` | меняет состояние или влияет на сеанс |
| `AT+QCFG="usbnet",2` | меняет состояние или влияет на сеанс |

#### `…/remodem.sh`

| Шаблон AT-команды | Оценка риска |
|---|---|
| `AT+CFUN=1,1` | меняет состояние или влияет на сеанс |
| `AT+QPOWD=0` | риск неизвестен |

#### `…/restartrun.sh`

| Шаблон AT-команды | Оценка риска |
|---|---|
| `AT+CFUN=1,1` | меняет состояние или влияет на сеанс |
| `AT+CFUN=15` | меняет состояние или влияет на сеанс |
| `AT+QPOWD=0` | риск неизвестен |

#### `…/scancmd.sh`

| Шаблон AT-команды | Оценка риска |
|---|---|
| `AT!BAND=00;!BAND=11` | меняет состояние или влияет на сеанс |
| `AT!BAND=11,"Test",0,` | меняет состояние или влияет на сеанс |
| `AT!BAND=11,"Test",0,00000100030818DF,0` | меняет состояние или влияет на сеанс |
| `AT!BAND=11,"Test",0,A300BA0E38DF,2,0,0,0` | меняет состояние или влияет на сеанс |
| `AT!ENTERCND="A710"` | риск неизвестен |
| `AT!ENTERCND="AWRONG"` | риск неизвестен |
| `AT!LTEINFO?` | обычно только чтение |
| `AT+GMR` | риск неизвестен |
| `AT+QCFG="band",0,` | меняет состояние или влияет на сеанс |
| `AT+QENG="neighbourcell"` | риск неизвестен |
| `AT+QNWPREFCFG="lte_band",` | меняет состояние или влияет на сеанс |
| `AT+VZWRSRP?` | обычно только чтение |
| `ATI` | обычно только чтение |

#### `…/setsim.sh`

| Шаблон AT-команды | Оценка риска |
|---|---|
| `AT+QUIMSLOT=$snn` | риск неизвестен |
| `AT+QUIMSLOT?` | обычно только чтение |

#### `…/simsel.sh`

| Шаблон AT-команды | Оценка риска |
|---|---|
| `AT+QUIMSLOT?` | обычно только чтение |

## Как пользоваться справочником

1. Найдите команду в таблице и уточните, где она используется.
2. Откройте [карточку семейства](README.md) и сверьте модель, версию прошивки и текущий набор интерфейсов.
3. Проверьте, что делает команда на этой версии устройства. Она может только читать данные, менять состояние модема или приводить к потере доступа.

Старые способы настройки приведены для справки. Не добавляйте их в автоматические сценарии без проверки.

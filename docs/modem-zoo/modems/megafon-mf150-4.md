# МегаФон MF150-4 (05c6:f00e, «Mobile.Router.L8D») · Веб-API

[← Модемный зоопарк](../README.md) · **Русский** · [English](megafon-mf150-4.en.md)

Источник — HAR веб-интерфейса владельца от 30.10.2026. Модем подключён к ПК с Windows, прошивка
`Mobile.Router.L8D.B06`, интерфейс `Mobile.Router.L8D.W06`, оборудование `Mobile.Router.L8D.D01`. Идентификаторы USB совпадают с UFI из `profiles/generic/ufi-05c6-f00e.json`. Внутри работает роутер RNDIS без AT-порта. Наблюдение с реального устройства, ранг 1. IMSI, IMEI, номера и тексты SMS исключены.

## Адрес и имя

- Адрес хранится в `dev_ip`. Заводское значение 192.168.100.1, DHCP выдаёт адреса от .100. У владельца модем с адресом 192.168.1.10 выдал 192.168.1.100 в подсети LAN роутера 192.168.1.1/24. Интернет через него не работал. Веб-интерфейс отвечал по `status.megafon.ru` — это собственное DNS-имя модема без перенаправления к оператору. С r121 служба сообщает о конфликте (mgr_clash.c).
- Подсеть меняется через `POST /wxml/set_sys_dhcp.xml`. Страница рассчитывает диапазон DHCP от .100 в подсети `dev_ip`.

## Чтение без авторизации

В HAR все запросы чтения `mark_*.w.xml` и POST к `/wxml/*.xml` обходились без cookie. Авторизация предусмотрена (`POST /wxml/post_login.xml`, `Name`, `password = md5(rand[0:3] + pwd + rand[3:8])`, `rand`, `login_check` со значением 4 или 7), но чтение доступно без неё. В ответе `mark_set_sys.w.xml` даже видны логин и пароль веб-интерфейса открытым текстом, а
`mark_about.w.xml` возвращает IMSI и IMEI. **Не записывайте эти ответы целиком в журналы или файлы.** С 30.10.2026 при запросе авторизации служба берёт `login_username` и `login_pwd` только в оперативную память. Они не попадают в отчёты, журнал и рабочий каталог.

## Запросы GET (параметр `?_=<ms>` отключает кеширование)

| URL | Вариант | Поля |
|---|---|---|
| `mark_home.w.xml` | Страница состояния | `op_mode` «LTE,LTE». Коды `netstatus` по порядку от 0 — статический адрес выкл./вкл., DHCP выкл./вкл., PPPoE выкл./вкл., запуск, набор, **8 отключено**, **9 подключено**. Поля `networkmode`, `rssi_info` «-99dBm,-10dB,6dB,-71dB» (по значениям RSRP, RSRQ, SINR, RSSI, в строке «Сигнал» видно только первое), `cell_info` «PLMN,ECI(dec),PCI?,PLMN+TAC(hex)+ECI(hex)» (например, 25001,1703939,450,…, ECI 0x1A0003 = eNB 6656, сота 3), `umts_*`, `geran_cell_info` (−1 при простое), `wan` (IP оператора), `pri` и `sec` (DNS) |
| `mark_title.w.xml` | Шапка, каждые 1–4 с | `cspn` (оператор), `netstatus`, `op_mode`, `roam`, `pin`, `rate` «down,up» (скорость), `systime` и признак непрочитанных SMS |
| `mark_conn.w.xml` | Статистика | `tx`, `rx`, `all` («162.58 KBytes»), `active_time` «hh:mm:ss» за сеанс. Итоги — `t_tx`, `t_rx`, `t_all`, `t_active_time` |
| `mark_set_net.w.xml` | APN | Три профиля `apn` (`apn_name`, `user`, `pwd`, `apn_apn`, `authmode`), `apn_active`, `dial_mode`, `ip_mode`, режим DNS |
| `mark_set_pin.w.xml` | PIN | `state`, оставшиеся попытки `pin` и `puk` |
| `mark_set_pf.w.xml` | Переадресация портов и клиенты | `user_list` (имя, IP, MAC), `pf_enable`, `pf_list`, `wan_ip` |
| `mark_about.w.xml` | Об устройстве | Версии прошивки и MAC. IMSI и IMEI не сохранять |
| `ussd_res.w.xml` | Опрос ответа USSD | `res` (до ответа «-») |

## Операции POST с данными формы

- Список SMS — `/wxml/sms_box.xml` `href=<box>&page=<n>`. Папки 0 — входящие, 1 — исходящие, 2 — черновики, 3 — мгновенные. На странице 20 сообщений.
  `sms_count` «unread,inbox,outbox,drafts». Для каждого сообщения `sms_id`, `sms_src` «1,<sender>» (начальный 0 означает отсутствие отправителя),
  `contact_name`, `sms_body` CDATA «1,<text>», `sms_time` «dd-mm-yyyy hh:mm:ss», `sms_status` (в HAR 1 — новое, 3 — прочитано). `sms_id` со значением «-» завершает список.
- Отметка о прочтении — `/wxml/sms_show.xml` `read_id=<id>`. **Бот не должен вызывать этот запрос.**
- Отправка — `/wxml/sms_send.xml` `d_number`, `d_content`, `d_time=yymmddhhmmss` → `submit` (1 отправлено, −1 ошибка в тесте владельца с коротким номером), `draft`.
- Удаление — `/wxml/sms_del.xml` `href=<box>&no20=<id>`.
- USSD — `/wxml/ussd_send.xml` (внутри сеанса `ussd_answer.xml`), `send=<code>`, затем опрос `ussd_res.w.xml`.
  `/wxml/ussd_cancel.xml` `cancel=1`.
- Соединение — `/wxml/conn.xml`. При `netstatus` равном 8 параметр `conn=0` подключает, `conn=1` отключает.
- Перезапуск — `/wxml/set_restore.xml` с `reset=1`. Несмотря на надпись «Настройки устройства будут сброшены», это именно перезапуск.
  **`restore=1` — сброс к заводским настройкам. Не использовать.** Есть также `/wxml/fota_op.xml` `reboot=1`.
- Сброс статистики — `/wxml/clear_ts.xml` `clear_ts=1`. Режим сети и выбор оператора — `set_net.xml`, `set_op.xml`, `op_list.xml`.

## Перспективы MedveModem

Помимо HiLink и ZTE, с 30.10.2026 в websig.c есть третий вариант веб-API, mark. Его признаки —
ответ `mark_title.w.xml` с `<title>` и `<dsc>`. Сигнал, RSRP, RSRQ, SINR, RSSI, сота, eNB, PCI, TAC и оператор берутся из `mark_home.w.xml` и `mark_title.w.xml`. Через `web-act` доступны сведения об IP WAN, трафике и версиях, смена подсети и действие «Перезагрузить модем» (`set_restore.xml reset=1`). SMS и USSD пока недоступны.

Конфликт LAN устраняется автоматически. В mgr_clash.c выбирается 192.168.100.1, при пересечении с LAN или сеансами других модемов — свободная подсеть с третьим октетом 101–120. Команда web-act subnet отправляет форму с полученными от модема данными входа (`set_sys_dhcp.xml`), затем интерфейс переподключается.

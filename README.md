# stm32-appcore — микроядро, статические компоненты и загружаемые апплеты (ABI 4) на STM32F407VET6

Прошивка для платы **DevEBox STM32F4XX M** (STM32F407VET6, Cortex-M4F, 168 МГц, 512 КБ Flash, 128 КБ SRAM + 64 КБ CCMRAM) с вытесняющим планировщиком **`kernel::rtos`**.

Ядро содержит только железо, планировщик, файловые системы, криптографию, сеть, загрузчик модулей и небольшой набор статических сервисов; все восемь апплетов — консоль `uart`, веб-стек `http`, `store`, `site`, RPC-консоль `rpc`, транспорты `coap`/`mqtt` и IoT-клиент `iot` — собираются в прошивку и публикуются через таблицу загрузчика как встроенные компоненты. `coap`, `mqtt`, `iot` и `rpc` регистрируются в слотах остановленными и стартуют по `load()` (автозапуск, консоль, `iot`), поэтому их жизненный цикл, `!APPS`, `!START`/`!STOP` и события `KERNEL_EVT_APP_CHG` остаются прежними. Загрузчик по-прежнему умеет исполнять `.app`-образы из `/flash/apps/`; для встроенных имён образ на флеше не нужен и не загружается.

> Живой мониторинг платы: [iot.cogitor.dev](https://iot.cogitor.dev) (логин `cogitor`, пароль `demodemo`).

![Дашборд мониторинга STM32F407 · CPU, Memory & Storage](docs/iot-monitoring-dashboard.png)

---

## Структура репозитория

```
CMakeLists.txt      общий entry point: собирает все target из корня репозитория
firmware/      прошивка appcore: src/ (микроядро и транспорт), cmake/, cmsis/, ld/, пресеты
applets/            исходники апплетов: runtime/, uart/, http/, site/, store/, coap/, mqtt/, iot/, rpc/ (все встроены в прошивку)
coprocessor/esp32c3/    прошивка моста 802.3 для ESP32-C3 (проект ESP-IDF)
shared/netlink/     общий контракт и COBS/CRC-кодек: компилируется в оба firmware и в хост-тесты
tests/              хост-тесты (doctest + CTest), отдельный CMake-проект
tools/              сборка апплетов, публикация, прошивка через UART/SWD, провижининг
docs/ site/ third_party/
```

Каждый target сохраняет собственную сборку: у `firmware` свои пресеты CMake и кросс-тулчейн, `coprocessor/esp32c3` — проект ESP-IDF, `tests` — сборка хостовым компилятором. Корневой проект сам ничего не компилирует: он оркестрирует эти три сборки (`firmware`, `host-tests`, `esp32c3`) и служит единой точкой входа.

---

## Архитектура

![Архитектура микроядра appcore и апплетов ABI 4](docs/architecture.svg)

Два уровня с версионированной границей **`KernelApi` (ABI 4)**:

1. **Микроядро (`firmware/src/`)** владеет железом, планировщиком, LittleFS, mbedTLS, сетевым мультиплексором, загрузчиком модулей, счётчиком загрузок (`boot_guard`) и каналом консоли (байты USART2 и SWD-мост).
2. **Апплеты (`applets/`)** — переносимые модули без libc (`-nostdlib`, ETL вместо STL). В этой сборке они статически слинкованы в прошивку и переиспользуют общий код из `firmware/src`; тот же исходник `tools/build_applet.py` умеет собрать и отдельный `.app` для старых ядер. С ядром апплеты говорят через `KernelApi`, между собой — через экспортируемые интерфейсы (`get_function`).

---

## Микроядро (`firmware/src/kernel/`)

| Приоритет | Поток | Стек | Роль |
| --- | --- | ---: | --- |
| `0` | `net-driver` | 4096 Б | Единственный владелец USART3 (DMA RX) и стека lwIP 2.2 (`NO_SYS=1`, raw API): netlink-мост до ESP32-C3, netif `wl0`, заглушка Ethernet `eth0` |
| `1` | `app-loop` | 5120 Б | Кооперативный `EventLoop`, `NetMux`, `ModuleLoader`, все апплеты, heartbeat PD12 (500 мс), аппаратный `IWDG` (≈8 с) |

### Подсистемы

* **`rtos`** — `rtos.{h,cpp}` + `rtos_port_cm4f.S`: `PendSV` с ленивым сохранением FPU, приоритетный битмап до 8 потоков, `Event`, `Mutex`, `sleep_ms`, `stack_unused_bytes`, `cpu_permille`.
* **`EventLoop`** — одноразовые и периодические таймеры, `post()`-колбэки, шина событий (`KERNEL_EVT_NET_UP`, `KERNEL_EVT_NET_DOWN`, `KERNEL_EVT_APP_CHG`).
* **`ServiceManager` + сервисы (`service/`)** — статический менеджер жизненного цикла встроенных сервисов: без кучи, таблица на 12 слотов, зависимость — маска только на более ранние слоты (граф ацикличен по построению). `bring_up()` вызывает `init()` и `start()` по порядку регистрации, при отказе останавливает уже поднятые в обратном порядке; `shut_down()` снимает всё в обратном порядке. Первые жильцы — `led_service` (LED), `heartbeat_service` (мигание PD12 через таймер `EventLoop`) и `applet_component`: адаптер, который вызывает точку входа встроенного модуля и регистрирует его имя в таблице загрузчика. Постоянные жильцы сервисного менеджера — консоль `uart`, HTTP-сервер `http`, приём файлов `store` и статика `site`: они всегда запущены и для остальных апплетов выглядят как обычные работающие апплеты. `rpc`, `iot` и транспорты `coap`/`mqtt` тоже встроены, но публикуются через `publish_on_demand()` (слот `STOPPED`) и поднимаются только по `load()` — из `autostart.txt`, консоли или самим `iot`. Поэтому порядок автозапуска и переключение транспортов не изменились.
* **`NetMux` + `LwipNetDriver`** — до 8 TCP/UDP-сокетов через lwIP 2.2 на самом STM32. Кадры 802.3 ходят по netlink-протоколу (COBS + CRC-32C, кредиты в байтах) через USART3 к ESP32-C3; тот прозрачно мостит их в Wi-Fi STA. `eth0` — заглушка под будущий PHY: линк всегда опущен, трафик идёт через `wl0`. После handshake скорость линии поднимается лестницей точных делителей (1,5 → 2,625 → 4,2 → 4,67 Мбод): ступень принимается только после нового handshake и зонда целостности (серия PING/PONG с крупной нагрузкой), а CRC-ошибки или потеря линка в 15-секундном окне стабилизации снимают её до следующей вниз; подъём повторяется после каждой перезагрузки C3.
* **`KernelCrypto`** — mbedTLS 3.6.8 (пул 20 КБ в CCMRAM), аппаратный RNG, SHA-256, HMAC, AES-128-CCM/GCM, `tls_wrap()` для **DTLS 1.2 PSK** и **TLS 1.2 PSK**, `tls_wrap_ex()` для **MQTTS** (ECDHE-ECDSA + проверка сертификата сервера по встроенному CA платформы).
* **`ModuleLoader`** — загрузка `.app` с флеша, CRC-32, релокация `R_ARM_ABS32`, разрешение зависимостей, подсчёт ссылок, `get_function()`, список автозапуска `apps/autostart.txt`. Выгрузка при ненулевом счётчике ссылок отклоняется. После смены состояния апплета шина событий получает `KERNEL_EVT_APP_CHG` с его именем. Слот может быть **встроенным** (`register_builtin`): компонент из прошивки виден через `load`, `state`, `info` и `get_function`, его `load` — успешная пустышка, `unload` отклоняется с `built-in component`, а `unload_all` его не трогает. Второй вид — **встроенный по требованию** (`register_builtin_on_demand`): слот публикуется остановленным, `load` вызывает activate-хук (точку входа модуля), `unload` — deactivate, отказ старта даёт `FAILED` с текстом `init failed` и разрешает повтор, а подсчёт ссылок, события и `unload_all` работают как у обычного апплета.
* **`boot_guard`** — счётчик неудачных загрузок и безопасный режим (см. ниже).
* **Консоль** — USART2 и SWD-мост отдают байты через `KernelConsoleApi`. Разбор протокола `UartLoader` и компонент `uart` встроены в прошивку. Файл `uart.app` на флеше нужен только старым ядрам: здесь имя `uart` уже занято встроенным компонентом, и образ не загружается.

### Контракт `KernelApi` (ABI 4, `firmware/src/kernel/kernel_api.h`)

| Таблица | Что предоставляет апплетам |
| --- | --- |
| `sys` | `now_ms`, `uptime_s`, `reboot`, `alloc`/`free`, `metrics` (CPU, RAM, Flash), `ccm_metrics` (CCMRAM, пул mbedTLS) |
| `loop` | `timer_add`, `timer_cancel`, `post`, `on_event`, `off_event` |
| `log` | `write`, `level`, `set_level`, `set_sink` (перехват логов в облако) |
| `hw` | `led_get`, `led_set`, `board_info` |
| `config` | `wifi_ssid/pass`, `upload_token`, `iot_host/product/device/token`, `iot_dtls`. Слоты `iot_port` и `iot_transport` зарезервированы и равны `NULL` (см. [Транспорт IoT](#транспорт-iot-выбор-во-время-работы)) |
| `fs` | LittleFS на `/flash` и `/fs`: `stat`, `list_dir`, `remove`, потоковые `read`/`write`, `format`, `usage` |
| `net` | `is_up`, `ip`, `listen`, `connect`, `send`, `close`, `close_listener` |
| `crypto` | `random`, `sha256`, `hmac_sha256`, `aes_ccm_*`, `tls_wrap/send/close` |
| `applet` | `load`, `unload`, `state`, `get_function`, `count`, `info` |
| `console` | `write`, `read` (USART2, затем SWD-мост), `set_mute` (глушит логи на консоли), `boot_command` (`!BOOT`) |

Новые таблицы и поля добавляются только в конец структур, поэтому уже собранные апплеты остаются совместимыми. Апплет, собранный под ABI 4 с таблицей `console`, нельзя загружать на ядро, где её нет: `console` в старой таблице лежит за пределами структуры.

---

## Консоль оператора: встроенный компонент `uart`

Протокол строк (`!PING`, `!LS`, `!PUT`, …) по-прежнему отделён от ядра, но собирается вместе с прошивкой: `AppletComponent` вызывает точку входа модуля при старте сервисов и регистрирует имя `uart` в таблице загрузчика, поэтому для остальных апплетов он выглядит как обычный запущенный апплет. Он опрашивает буферы приёма каждые 10 мс и передаёт байты в `UartLoader`. Оба канала (USART2 и SWD-мост) обслуживает один и тот же разбор.

```mermaid
sequenceDiagram
    participant PC as tools/uart_upload.py
    participant Bridge as USART2 / SWD-мост
    participant Kernel as KernelConsoleApi
    participant Uart as uart (10 мс)
    participant Loader as UartLoader

    PC->>Bridge: !PING\n
    Uart->>Kernel: read(buf, 64)
    Kernel-->>Uart: байты (USART2, затем SWD)
    Uart->>Loader: feed(buf)
    Loader->>Kernel: write("!OK PONG\n")
    Kernel-->>PC: ответ
```

| Команда | Действие |
| --- | --- |
| `!PING` | Проверка связи (`!OK PONG`) |
| `!LS <flash\|sd> [dir]` | Список файлов |
| `!PUT <flash\|sd> <path> <size> <crc32>` | Начать запись файла (ответ `!OK READY`) |
| `!D <seq> <crc32> <base64>` | Кусок файла с проверкой CRC-32 и порядковым номером |
| `!END` | Завершить запись: проверка размера и CRC файла (`!OK STORED <n>`) |
| `!ABORT` | Прервать запись и закрыть файл |
| `!RM <flash\|sd> <path>` | Удаление файла |
| `!APPS`, `!START <name>`, `!STOP <name>` | Состояние, запуск и остановка апплетов |
| `!BOOT [normal\|safe]` | Статус загрузчика или выбор режима на следующий сброс |
| `!WIFI [status\|connect\|disconnect]` | Состояние netlink и Wi-Fi (`ready`, `ssid`, `rssi`, `ip`, `baud`, счётчики) или управление подключением C3 |
| `!REBOOT` | Перезагрузка через 100 мс |

Ограничения:
* `!STOP uart` отклоняется: консоль — встроенный компонент, таблица апплетов отказывает в выгрузке (`built-in component`). Для перезапуска — `!REBOOT`.
* При остановке компонента во время передачи файла `deinit` обрабатывает `!ABORT`, чтобы не оставить открытый недописанный файл.
* **USART2 RX на текущей плате не отвечает** (проверить разводку PA3, см. ниже). Рабочий канал — SWD-мост.

## Консоль по RPC: `rpc`

Та же команда, что у `uart`, но вход — RPC-метод **`cmd`** с параметром `line`. `iot` пересылает строку в экспорт `rpc.v1`, а ответ консоли приходит в поле `data.text`. Например, `cmd {"line": "APPS"}` возвращает `!OK http=running,…`. `rpc` — встроенный компонент по требованию: его код лежит в прошивке, а слот загрузчика стартует и останавливается через `load`/`unload`, как у прежнего `rpc.app`.

* Разрешены команды, которые завершаются за один вызов: `PING`, `LS`, `APPS`, `START`, `STOP`, `BOOT`.
* Отклоняются с `!ERR command not allowed over RPC`: `PUT`, `D`, `END`, `ABORT`, `RM` (передача файлов) и `REBOOT`. Для перезагрузки есть RPC `reboot`.
* **Установка апплета по RPC.** Файлы `apps/<name>.app` и `apps/<name>.json` передаются через RPC `applet` с действиями `install-begin`, `install-chunk` (по 192 байта), `install-end`, `install-abort`. `iot` пересылает их в `rpc.v1` `transfer`, который принимает только `!PUT`, `!D`, `!END`, `!ABORT` в `apps/`. Цель не может быть `iot` и не может быть запущенным апплетом. Передача без чанков 30 с обрывается сама. Протокол и коды ошибок: [`docs/iot-platform-applets-spec.md`](docs/iot-platform-applets-spec.md), раздел 3.6.3. В этой прошивке `coap`, `mqtt`, `iot` и `rpc` встроены: слот имени уже занят, образ с флеша не исполняется, поэтому обновляются они перепрошивкой ядра. Передача образов остаётся для старых ядер и модулей, которых нет в прошивке.
* `applet` `info` отдаёт манифест и конфиг `/flash/cfg/<name>.json`, если тот не больше 512 байт.
* Нельзя остановить из консоли `rpc`, `iot`, `coap`, `mqtt`. Транспорт переключается RPC `applet` `transport.set` (ответ `scheduled`, hot-switch ~400 мс). `stop`/`start` для `mqtt`/`coap` → `409 use transport.set`. Консольный `START` неактивного транспорта `iot` отменяет через 50 мс: одновременно работает только активный.
* Текст ответа обрезается до 255 байт. Если `rpc` не запущен, `cmd` отвечает кодом `503`.
* **Память.** Все апплеты резидентны в FLASH и не копируются в кучу: прежние отказы `out of memory` при совместном `coap`+`mqtt`+`rpc` и фрагментация кучи после серии загрузок больше не возникают. Куча в линкер-скрипте уменьшена до 8 КБ и нужна только динамическим `.app` на старых ядрах.

---

## Загрузка и безопасный режим

Если плата уходит в перезагрузки (апплет падает при старте, зависает `app-loop`, срабатывает `IWDG`), она не должна застрять в цикле. Счётчик неудачных загрузок хранится в **backup SRAM** (`0x40024000`, 4 КБ). Он переживает программный сброс и сброс `IWDG`, но обнуляется при пропадании `VDD`.

| Событие | Результат |
| --- | --- |
| `app-loop` проработал **60 с** | Счётчик обнуляется |
| **3 нездоровые загрузки подряд** | Следующая загрузка — безопасный режим |
| Безопасный режим | Встроенные `uart`, `http`, `store`, `site` работают всегда. Загрузчик поднимает только `iot` — тот сам активирует выбранный транспорт; `rpc` остаётся остановленным. `apps/autostart.txt` **не перезаписывается** |
| Выход | `!BOOT normal` и перезагрузка. Режим липкий: сам он не выключается, чтобы сломанный апплет не давал цикл «3 падения → 1 удачная загрузка» |

Если `autostart.txt` отсутствует, ядро запрашивает список по умолчанию `uart`, `http`, `store`, `site`, `iot`: все имена встроенные, постоянные компоненты сразу считаются запущенными, а `iot` загрузчик активирует через `load`.

```mermaid
sequenceDiagram
    participant MCU as Сброс
    participant Guard as boot_guard (backup SRAM)
    participant Loader as ModuleLoader
    participant App as app-loop

    MCU->>Guard: begin(): unhealthy += 1
    alt unhealthy ≤ 3
        Guard->>Loader: autostart.txt (uart, http, store, site, iot, …)
    else 4-я нездоровая загрузка подряд
        Guard->>Loader: безопасный режим: uart, http, store, iot
    end
    App->>Guard: 60 с аптайма → mark_healthy() (unhealthy = 0)
```

**Что ловится:** перезагрузки, зависания `app-loop` (сброс `IWDG`), падения, уходящие в бесконечный цикл (в том числе `HardFault`, обработчик которого зависает).
**Что не ловится:** плата работает, но не отвечает по сети. Такое состояние диагностируется по консоли: `!APPS`, `!BOOT`.

**Защита от падения `uart`:** раньше флаг `uart_loading` в backup SRAM позволял пропустить падающий `uart.app` на одну загрузку. Со встроенной консолью загрузка `uart` ничего не делает — слот уже занят, — поэтому механизм теперь актуален только для старых прошивок, которые ещё грузят консоль из образа.

```bash
python tools/uart_upload.py COM3 boot            # статус: running, sticky, unhealthy
python tools/uart_upload.py COM3 boot normal     # выйти из безопасного режима при следующем сбросе
python tools/uart_upload.py COM3 reboot
```

---

## Апплеты

### Формат `.app` и метаданные

Апплет собирается `tools/build_applet.py` с базовым адресом `0` (`-mword-relocations`, `--emit-relocs`, `-nostdlib`, `-Os`). Рядом создаётся манифест `<name>.json` (описание, версия, зависимости, `properties` для UI). Манифест лежит на флеше и не занимает SRAM.

В этой прошивке те же исходники компилирует CMake и линкует в `appcore` (по одному символу `*_applet_info` на модуль), поэтому `.app` и манифест для встроенных имён не нужны. Формат ниже сохраняется для старых ядер и будущих модулей, которых нет в прошивке.

```text
+-----------------------+------------------------+----------------------------+---------+
| AppletHeader (48 Б)   | Тело образа (.text +   | Таблица релокаций          | CRC-32  |
| magic, abi=4, sizes,  | .rodata + .data)       | (смещения R_ARM_ABS32)     | (4 Б)   |
| entry_offset, crc     |                        |                            |         |
+-----------------------+------------------------+----------------------------+---------+
```

Исходники апплетов: `applets/<name>/<name>_applet.cpp`. Для `.app` общий код из `firmware/src` подключается через `EXTRA_SOURCES` в `tools/build_applet.py`; при статической сборке те же общие файлы (`coap_codec.cpp`, `mqtt_codec.cpp`, `mqtt_frame.cpp`, `uart_loader.cpp`) перечислены в `firmware/CMakeLists.txt`.

### Жизненный цикл и связывание модулей

```mermaid
sequenceDiagram
    participant Loader as ModuleLoader
    participant Flash as /flash/apps/ (старые ядра)
    participant Heap as SRAM Heap (8 КБ)
    participant Iot as iot (встроен по требованию)
    participant Coap as coap (встроен по требованию)

    Note over Loader: uart/http/store/site — постоянные builtin-слоты (RUNNING)
    Loader->>Iot: load("iot") → activate-хук → iot_applet_init(KernelApi)
    Iot->>Loader: applet.load("coap")
    Loader->>Coap: activate-хук → coap_applet_init() — без образа и кучи
    Iot->>Loader: applet.get_function("coap", "coap.v1")
    Loader-->>Iot: const CoapApiV1 (код в FLASH)
    Iot->>Coap: coap.v1 connect/send
    Note over Loader: unload("coap") → deinit, слот STOPPED, APP_CHG
    Note over Flash,Heap: если имя не встроено, .app по-прежнему копируется в кучу и релоцируется
```

### Набор апплетов

| Апплет | Тип | Экспорт | Зависимости | Назначение |
| --- | --- | --- | --- | --- |
| `uart` | встроен (сервис) | — | — | Консоль оператора: всегда запущена, для апплетов выглядит как `uart` |
| `http` | встроен (сервис) | `http.v1` | — | HTTP/1.1-сервер: маршрутизация, `/api/status`, `/api/led/*`, `/ip`, текстовый 404 |
| `store` | встроен (сервис) | — | `http` | Потоковая запись `PUT /flash/<path>`, `PUT /fs/<path>` (`X-Upload-Token`), форматирование |
| `site` | встроен (сервис) | — | `http` | Статика и `.gz` из `/flash/site/`, HTML 404 (`/flash/site/404.html` или встроенная) |
| `coap` | встроен по требованию | `coap.v1` | — | RFC 7252 CoAP + Observe + Block1/Block2, UDP или DTLS 1.2 PSK |
| `mqtt` | встроен по требованию | `mqtt.v1` | — | MQTT 5.0 (CONNECT/PUBLISH/SUBSCRIBE/PINGREQ), TCP или TLS |
| `rpc` | встроен по требованию | `rpc.v1` | — | Консоль по RPC (метод `cmd`) и передача файлов для установки (`transfer`) |
| `iot` | встроен по требованию | — | `coap` или `mqtt` (выбирается во время работы) | Клиент Cogitor IoT v1: телеметрия (10 с), NTP, логи, атрибуты, RPC |

«Встроен по требованию» — слот публикуется остановленным; `load()` вызывает точку входа модуля, `unload()` — `deinit`. Для всех восьми имён `.app`-образ на флеше не нужен: код живёт в FLASH и занимает ~50 КБ вместе с общим сетевым кодом, освободив соответствующую кучу.

---

## Транспорт IoT: выбор во время работы

`iot` не содержит собственного сетевого кода. Он работает через `coap.v1` или `mqtt.v1`, то есть через API того транспортного компонента, который **запущен прямо сейчас**. Транспорт не выбирается при сборке: ни переменная CMake, ни макрос не задают его. `iot` и оба транспорта встроены в прошивку, но загрузчик активирует и останавливает их слоты по `load`/`unload` — переключение осталось горячим.

**Правило выбора** (при старте `iot` и при каждом его перезапуске):

| Что запущено | Транспорт |
| --- | --- |
| Только `coap` | CoAP |
| Только `mqtt` | MQTT |
| Оба | CoAP (предпочтительный) |
| Ни одного | CoAP: `iot` сам загружает `coap` (активирует его встроенный слот) |

**Переключение во время работы:**

| Событие | Реакция `iot` |
| --- | --- |
| RPC `applet` `transport.set` | `scheduled` → через ~400 мс unload текущего + load выбранного (без reboot) |
| `applet` `stop`/`start`/`restart` для `mqtt`/`coap` | `409 use transport.set` |
| Старт неактивного транспорта (консольный `START`, остаток `autostart.txt`) | Через 50 мс `iot` останавливает его: работает только активный |
| Внезапная остановка активного транспорта (консоль/crash) | Через 50 мс подключение через второй транспорт |
| Перезапуск `iot` | Транспорт выбирается заново по правилу выше |

`transport.set` отвечает до переключения: RPC идёт по текущему транспорту, его нельзя выгрузить из того же стека.

```mermaid
sequenceDiagram
    participant P as IoT Platform
    participant I as iot
    participant C as coap
    participant M as mqtt

    P->>I: RPC applet {action: transport.set, transport: mqtt}
    I-->>P: ответ «scheduled»
    Note over I: таймер 400 мс
    I->>C: unload()
    I->>M: load() + attach
    Note over I: таймер 50 мс
    I->>P: CONNECT (MQTT over TLS 1.2, TCP 8883)
```

**Порты.** MQTT: `8883` (MQTTS, TLS 1.2 ECDHE-ECDSA, сертификат сервера `iot-mqtt.cogitor.dev` проверяется по встроенному CA платформы) или `1883` (plain TCP). Выбор задаёт сборочный флаг `IOT_MQTT_TLS` (CMake, по умолчанию `1`); он передаётся ядру как `config.iot_mqtts`. CoAP на `5684` (DTLS 1.2 PSK) или `5683` (plain UDP); выбор задаёт `IOT_COAP_DTLS` (по умолчанию `1`), ядру — `config.iot_dtls`. Оба флага не зависят от того, какой транспорт запущен.

**Интеграция с IoT Platform.** `iot` публикует `features: ["applets","rpc","uart"]`, объект `transport` (`active` / `available`) и RPC **`applet`** (`list | info | status | start | stop | restart | remove | transport.set | config-get | config-set | install-*`) плюс **`cmd`**. Все апплеты — `kind: external`. Контракт — в [`docs/iot-platform-applets-spec.md`](docs/iot-platform-applets-spec.md) (общий UI с embed-framework).

Телеметрия `/v1/t` идёт тремя пакетами до 256 байт (лимит CoAP NON без Block1): система и CPU, ёмкости CCMRAM/crypto/внешней flash/SD, а также состояние линии и радио — `wifiRssiDbm`, `wifiChannel`, `wifiSsid`, `linkBaud`, `linkReady`, `linkCrcErrors`, `linkOversize`, `linkRxFrames`, `linkTxFrames`.

![Управление апплетами устройства STM32F407 в Cogitor IoT](docs/iot-device-applets.png)

---

## Что где лежит на железе

### Карта памяти STM32F407VET6 (`ld/STM32F407VE.ld`)

| Область | Адрес | Размер | Содержимое |
| --- | --- | ---: | --- |
| **Flash (код ядра)** | `0x08000000` | 384 КБ | Ядро `appcore`: драйверы, `kernel::rtos`, LittleFS, mbedTLS (PSK + X.509/ECDSA), `KernelRuntime`, `boot_guard`, общий сетевой код и все восемь встроенных компонентов (`uart`, `http`, `store`, `site`, `rpc`, `iot`, `coap`, `mqtt`). Около **245 КБ** (`.text` + `.data`) |
| **Flash (сектор 7)** | `0x08060000` | 128 КБ | `DeviceSecrets` + `FlashConfig` (CRC-32): Wi-Fi, IoT-креды, настройки |
| **Main SRAM (DMA)** | `0x20000000` | 128 КБ | Куча (8 КБ) для динамических `.app`, стеки `app-loop` (5 КБ) и `esp-driver` (2 КБ), DMA UART, буфер SWD-моста; занято около 70 КБ |
| **CCMRAM (non-DMA)** | `0x10000000` | 64 КБ | Пул mbedTLS (20 КБ), `g_lwip_net`, LittleFS, `KernelTlsSession`, `ModuleLoader`/`EventLoop`, пулы lwIP (`PBUF_POOL`, PCB/TCP_SEG/ARP); занято около 58 КБ |
| **Backup SRAM** | `0x40024000` | 4 КБ | Счётчик загрузок и флаги `boot_guard` (безопасный режим, `uart_loading`) |

### Файловые системы

```text
W25Q16 (2 МБ, SPI1, LittleFS → /flash/)
├── apps/
│   ├── autostart.txt      # список апплетов автозапуска
│   ├── <name>.app         # образы динамических модулей (в текущей прошивке все апплеты встроены; образы нужны старым ядрам)
│   └── <name>.json        # манифесты метаданных и properties для iot-platform
├── cfg/
│   └── iot.json           # настройки апплета iot (logsEnabled, logLevel)
└── site/                  # статика для встроенного site

microSD (SDIO, LittleFS → /fs/)   # опционально: -DSDCARD_SUPPORT=ON
└── boot.txt               # счётчик загрузок платы
```

### Подключение периферии

| Периферия | Пины STM32 | Назначение |
| --- | --- | --- |
| ESP32-C3 (netlink) | UART: PB10 (TX), PB11 (RX); SPI: PB12 (CS), PB13 (SCK), PB14 (MISO), PC3 (MOSI); READY: PC0 → C3 GPIO10 | Мост 802.3 в Wi-Fi. UART: 460800 → 4.67 Мбод с OVER8, DMA. SPI: slave SPI2, 5 МГц, mode 0, клокирование по уровню READY |
| Консоль (USART2) | PA2 (TX), PA3 (RX) | Логи и встроенная консоль `uart`, 115200 бод. TX работает; RX на текущей плате не отвечает |
| W25Q16 (SPI1) | PA15 (CS), PB3 (SCK), PB4 (MISO), PB5 (MOSI) | Внешняя флеш 2 МБ (`/flash/`) |
| microSD (SDIO) | PC8–PC12, PD2 | Карта памяти (`/fs/`); опционально, `-DSDCARD_SUPPORT=ON` |
| LED / heartbeat | PA1 / PD12 | Управляемый LED / системный пульс |
| SWD | PA13 (SWDIO), PA14 (SWCLK) | Прошивка, отладка и SWD-мост консоли. SWO не выведен: PB3 занят W25Q16 |

![STM32F4 → ESP32-C3: прозрачный мост 802.3 по UART (netlink)](docs/esp32c3-stm32f4-uart.svg)

![ST-Link → STM32F4: подключение по SWD](docs/stlink-stm32f4-swd.svg)

---

## Сборка, прошивка и тесты

Требуются `arm-none-eabi-gcc`/`g++`, `cmake`, `ninja`, Python 3 и OpenOCD.

### Корень репозитория: всё сразу

```bash
cmake --preset default
cmake --build --preset default      # firmware + апплеты + хост-тесты + мост ESP32-C3

cmake --build build --target firmware       # только STM32
cmake --build build --target host-tests     # только сборка хост-тестов
cmake --build build --target host-test-run  # сборка + ctest
cmake --build build --target esp32c3        # только мост ESP32-C3
cmake --build build --target esp32c3-flash  # прошивка моста (нужен -DIDF_PORT=COM6)
```

Прежде чем вызывать под-сборки, корень пересобирает их конфигурацию, поэтому изменения в `CMakeUserPresets.json` и `.env` подхватываются без чистки. Детали:

* ESP-IDF ищется по `IDF_PATH` (переменная окружения или `-DIDF_PATH=<esp-idf>`). Без него корень собирает firmware и тесты, а `esp32c3` пропускается с сообщением.
* Хост-пресет выбирается автоматически: `host-local` из `tests/CMakeUserPresets.json`, если он там объявлен, иначе `host`. Переопределяется через `-DHOST_TEST_PRESET=<preset>`.
* Пресет STM32 по умолчанию `stm32-debug`, переопределяется через `-DSTM32_PRESET=stm32-release`.
* Корень передаёт найденный `CMAKE_MAKE_PROGRAM` (ninja) в под-сборки; если ninja не в `PATH` при конфигурации корня, задайте его явно: `-DCMAKE_MAKE_PROGRAM=<path>`.
* Физический канал моста выбирается один раз на оба конца: `-DNETLINK_TRANSPORT=uart` (по умолчанию) или `spi`. Сборки `uart` и `spi` взаимно исключающие — прошивки с разными каналами не соединятся и напишут предупреждение в лог (бит `kFeatureSpi` в HELLO).
* Поддержка microSD (SDIO) выключена по умолчанию: `-DSDCARD_SUPPORT=ON` собирает стек SDIO и монтирует `/fs`. Без неё `/flash` и апплеты работают как обычно, а том `/fs` просто не смонтирован.

### STM32: команды из каталога таргета

```bash
cd firmware

# 1. Микроядро со всеми встроенными апплетами: build/debug/appcore.elf
#    (тот же таргет по привычке собирает .app + .json в build/debug/apps — они нужны старым ядрам)
cmake --preset stm32-debug
cmake --build --preset stm32-debug --target appcore applets

# 2. Запись секретов в сектор 7 Flash (один раз)
cmake --build --preset stm32-debug --target provision_secrets

# 3. Прошивка микроядра по SWD
cmake --build --preset stm32-debug --target flash_appcore

# 4. Из корня репозитория: запуск iot по SWD (все апплеты встроены; put-apps нужен только старым ядрам)
cd ../..
python tools/uart_upload.py swd start iot
python tools/uart_upload.py swd apps

# Обновление статики по сети через встроенный store (требует UPLOAD_TOKEN):
python tools/publish_site.py <device-ip>
```

### Прошивка моста ESP32-C3 (`coprocessor/esp32c3/`)

Отдельный проект ESP-IDF 5.5.1: Wi-Fi STA, прозрачный мост 802.3 и OTA в два слота. Собирается независимо от ядра (из корня те же шаги выполняют `esp32c3` и `esp32c3-flash`):

```bash
cd coprocessor/esp32c3
idf.py set-target esp32c3
idf.py build
idf.py -p <port> flash monitor
```

UART1 моста: TX GPIO4 → PB11, RX GPIO5 ← PB10, GND общий. NVS модуля хранит ssid/pass, если `WIFI_CONFIG` пришёл с флагом `SAVE`. Форматы `WIFI_STATUS`, `WIFI_SCAN`, `IF_INFO`, `STATS` и OTA зафиксированы в `shared/netlink/net_link_proto.h`.

SPI-канал (вместо UART, собирается с `-DNETLINK_TRANSPORT=spi` на обоих концах): C3 — SPI2 master, STM32 — SPI2 slave. C3 GPIO5 → PB12 (CS), GPIO4 → PB13 (SCK), GPIO3 → PC3 (MOSI), GPIO2 → PB14 (MISO), STM32 PC0 → C3 GPIO10 (READY), GND общий. CS на каждую DMA-транзакцию ~1 КиБ, остаток дополняется `0x00`. C3 клокирует, только пока его TX не пуст или READY высок; раз в 500 мс уходит один пробный чанк, чтобы канал работал и без READY. 10 и 8 МГц на этой разводке давали CRC-ошибки, поэтому шина работает на 5 МГц. Смена скорости в SPI-сборке отключена.

### Обновление с прошивки без `uart.app`

Ядро до ABI 4 с таблицей `console` не умеет запускать `uart.app`. Порядок обновления:

1. Залить файлы с работающей старой прошивкой по SWD, не меняя `autostart.txt`: `put firmware/build/debug/apps/uart.app apps/uart.app` и `uart.json`.
2. Записать `autostart.txt`, где `uart` стоит первым. Старое ядро читает этот файл только при загрузке, поэтому до перепрошивки ничего не меняется.
3. Прошить новое ядро (`flash_appcore`) и проверить `swd ping`, `swd apps`, `swd boot`.

Если записать `uart` в `autostart.txt` до прошивки, старое ядро при следующей перезагрузке запустит `uart.app` без таблицы `console` и может упасть.

### Хост-тесты (doctest + CTest)

Ядро (`EventLoop`, `ServiceManager` с `HeartbeatService` и `AppletComponent`, постоянные и стартующие по требованию встроенные слоты `ModuleLoader`, `NetMux`, netlink-кодек и политика default-netif, протокол `UartLoader`, политика безопасного режима `boot_policy`), кодеки и апплеты тестируются на хосте. Тесты `iot` покрывают оба транспорта и переключение между ними:

```bash
cmake -S tests -B build/host-tests
cmake --build build/host-tests
ctest --test-dir build/host-tests --output-on-failure
```

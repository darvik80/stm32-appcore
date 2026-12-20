# stm32-appcore — микроядро, статические компоненты и Lua (ABI 4) на STM32F407 и STM32H743

Одно ядро собирается для двух плат:

| Пресет | Плата | МК | Образ |
| --- | --- | --- | --- |
| `stm32-debug`, `stm32-release` | **DevEBox STM32F4XX M** | STM32F407VET6, Cortex-M4F, 168 МГц, 512 КБ Flash, 128 КБ SRAM + 64 КБ CCMRAM | `appcore.elf` |
| `h743-debug`, `h743-release` | **DevEBox STM32H7XX_M** | STM32H743VIT6, Cortex-M7, SYSCLK 400 МГц, 2 МиБ Flash, 512 КиБ AXI SRAM + 128 КиБ DTCM | `appcore_h743.elf` |

Планировщик — вытесняющий **`kernel::rtos`**.

История изменений: [CHANGELOG.md](CHANGELOG.md).

Ядро содержит только железо, планировщик, файловые системы, криптографию, сеть, таблицу встроенных компонентов, сервис Lua и небольшой набор статических сервисов; все восемь апплетов — консоль `uart`, веб-стек `http`, `store`, `site`, RPC-консоль `rpc`, транспорты `coap`/`mqtt` и IoT-клиент `iot` — собираются в прошивку и публикуются через таблицу загрузчика как встроенные компоненты. `coap`, `mqtt`, `iot` и `rpc` регистрируются в слотах остановленными и стартуют по `load()` (автозапуск, консоль, `iot`), поэтому их жизненный цикл, `!APPS`, `!START`/`!STOP` и события `KERNEL_EVT_APP_CHG` остаются прежними. Динамические `.app`-образы больше не загружаются: весь код живёт в FLASH. Вместо этого консоль умеет запускать сценарии Lua 5.4.7 с доступом к ядру (`!LUA run <path>`).

> Живой мониторинг платы: [iot.cogitor.dev](https://iot.cogitor.dev) (логин `cogitor`, пароль `demodemo`).

![Дашборд мониторинга STM32F407 · CPU, Memory & Storage](docs/iot-monitoring-dashboard.png)

---

## Структура репозитория

```
CMakeLists.txt      общий entry point: собирает все target из корня репозитория
firmware/      прошивка appcore: src/ (микроядро и транспорт), cmake/, cmsis/, ld/, пресеты
applets/            исходники апплетов: runtime/, uart/, http/, site/, store/, coap/, mqtt/, iot/, rpc/ (все встроены в прошивку)
tests/              хост-тесты (doctest + CTest), отдельный CMake-проект
tools/              публикация статики, прошивка через UART/SWD, провижининг
docs/ site/ third_party/
```

Мосты Wi-Fi (ESP32-C3 и BW16), общий протокол netlink и STM32-часть канала
живут в отдельном репозитории **netbridge** и подключаются к прошивке как
компонент `netbridge::stm32`.

Каждый target сохраняет собственную сборку: у `firmware` свои пресеты CMake и кросс-тулчейн, `tests` — сборка хостовым компилятором. Корневой проект сам ничего не компилирует: он оркестрирует эти две сборки (`firmware`, `host-tests`) и служит единой точкой входа.

---

## Архитектура

![Архитектура микроядра appcore и апплетов ABI 4](docs/architecture.svg)

Два уровня с версионированной границей **`KernelApi` (ABI 4)**:

1. **Микроядро (`firmware/src/`)** владеет железом, планировщиком, LittleFS, mbedTLS, сетевым мультиплексором, загрузчиком модулей, счётчиком загрузок (`boot_guard`) и каналом консоли. На STM32F407 консоль идёт через USART2 и SWD-мост. На STM32H743 вывод и ввод консоли идут через USB CDC на разъёме USB-C (PA11/PA12), а копия вывода пишется в кольцо SWD-лога `g_swd_log_bridge`.
2. **Апплеты (`applets/`)** — переносимые модули без libc (`-nostdlib`, ETL вместо STL), статически слинкованные в прошивку; они переиспользуют общий код из `firmware/src`. С ядром апплеты говорят через `KernelApi`, между собой — через экспортируемые интерфейсы (`get_function`).

---

## Микроядро (`firmware/src/kernel/`)

| Приоритет | Поток | Стек | Роль |
| --- | --- | ---: | --- |
| `0` | `net-driver` | 8192 Б | Единственный владелец канала netlink (USART3 или SPI2 slave, DMA) и стека lwIP 2.2 (`NO_SYS=1`, raw API): netlink-мост до ESP32-C3, netif `wl0`, заглушка Ethernet `eth0` |
| `1` | `app-loop` | 16384 Б | Кооперативный `EventLoop`, `NetMux`, `ModuleLoader`, все апплеты, `LuaService`, heartbeat (500 мс; PD12 на F407, PE1 на H743), аппаратный `IWDG` (≈8 с) |

### Подсистемы

* **`rtos`** — `rtos.{h,cpp}` + `rtos_port_cm4f.S`: `PendSV` с ленивым сохранением FPU, приоритетный битмап до 8 потоков, `Event`, `Mutex`, `sleep_ms`, `stack_unused_bytes`, `cpu_permille`.
* **`EventLoop`** — одноразовые и периодические таймеры, `post()`-колбэки, шина событий (`KERNEL_EVT_NET_UP`, `KERNEL_EVT_NET_DOWN`, `KERNEL_EVT_APP_CHG`).
* **`ServiceManager` + сервисы (`service/`)** — статический менеджер жизненного цикла встроенных сервисов: без кучи, таблица на 12 слотов, зависимость — маска только на более ранние слоты (граф ацикличен по построению). `bring_up()` вызывает `init()` и `start()` по порядку регистрации, при отказе останавливает уже поднятые в обратном порядке; `shut_down()` снимает всё в обратном порядке. Первые жильцы — `led_service` (LED), `heartbeat_service` (мигание PD12 через таймер `EventLoop`) и `applet_component`: адаптер, который вызывает точку входа встроенного модуля и регистрирует его имя в таблице загрузчика. `lua_service` держит ленивый `lua_State` и пул памяти сценариев. Постоянные жильцы сервисного менеджера — консоль `uart`, HTTP-сервер `http`, приём файлов `store` и статика `site`: они всегда запущены и для остальных апплетов выглядят как обычные работающие апплеты. `rpc`, `iot` и транспорты `coap`/`mqtt` тоже встроены, но публикуются через `publish_on_demand()` (слот `STOPPED`) и поднимаются только по `load()` — из `autostart.txt`, консоли или самим `iot`. Поэтому порядок автозапуска и переключение транспортов не изменились.
* **`NetMux` + `LwipNetDriver`** — до 8 TCP/UDP-сокетов через lwIP 2.2 на самом STM32. Кадры 802.3 ходят по netlink-протоколу (COBS + CRC-32C, кредиты в байтах) через USART3 или SPI2 к ESP32-C3; тот прозрачно мостит их в Wi-Fi STA. Каждая сторона выдаёт соседу кредит 11680 байт, как окно TCP 8 × 1460. Если обе стороны объявили `Ack`, кадр Data несёт номер последовательности и при отсутствии подтверждения передаётся снова. Кольца приёма DMA и очередь передачи SPI имеют размер 16384 байта. Окна TCP: `TCP_MSS` 1460, `TCP_WND` и `TCP_SND_BUF` по 8 × MSS. `eth0` — заглушка под будущий PHY: линк всегда опущен, трафик идёт через `wl0`. После handshake скорость линии поднимается лестницей точных делителей (1,5 → 2,625 → 4,2 → 4,67 Мбод): ступень принимается только после нового handshake и зонда целостности (серия PING/PONG с крупной нагрузкой), а CRC-ошибки или потеря линка в 15-секундном окне стабилизации снимают её до следующей вниз; подъём повторяется после каждой перезагрузки C3.
* **`KernelCrypto`** — mbedTLS 3.6.8 (пул 20 КБ в CCMRAM), аппаратный RNG, SHA-256, HMAC, AES-128-CCM/GCM, `tls_wrap()` для **DTLS 1.2 PSK** и **TLS 1.2 PSK**, `tls_wrap_ex()` для **MQTTS** (ECDHE-ECDSA + проверка сертификата сервера по встроенному CA платформы).
* **`ModuleLoader`** — таблица жизненного цикла встроенных компонентов: имена, состояния, объявленные зависимости, подсчёт ссылок, `get_function()` и список автозапуска `apps/autostart.txt`. Образы не читаются, не релоцируются и не размещаются в памяти. Выгрузка при ненулевом счётчике ссылок отклоняется. После смены состояния апплета шина событий получает `KERNEL_EVT_APP_CHG` с его именем. Слот может быть **встроенным** (`register_builtin`): компонент из прошивки виден через `load`, `state`, `info` и `get_function`, его `load` — успешная пустышка, `unload` отклоняется с `built-in component`, а `unload_all` его не трогает. Второй вид — **встроенный по требованию** (`register_builtin_on_demand`): слот публикуется остановленным, `load` вызывает activate-хук (точку входа модуля), `unload` — deactivate, отказ старта даёт `FAILED` с текстом `init failed` и разрешает повтор, а подсчёт ссылок, события и `unload_all` работают как у обычного апплета.
* **`boot_guard`** — счётчик неудачных загрузок и безопасный режим (см. ниже).
* **Консоль** — на F407 байты идут через USART2 и SWD-мост, на H743 через USB CDC на USB-C и кольцо SWD-лога. Оба варианта отдают байты через `KernelConsoleApi`. Разбор протокола `UartLoader` и компонент `uart` встроены в прошивку; имя `uart` уже занято встроенным компонентом, и никакой образ с флеша не загружается. SWD-лог H743 читается скриптом `tools/log_view.py`; кольцо `g_swd_log_bridge` вмещает 8192 байта и отбрасывает новые байты, когда заполнено. Чтение по SWD останавливает ядро.
* **`LuaService`** — встроенный Lua 5.4.7 (`LUA_32BITS=1`) без `io`, `os`, `package` и `debug`. Состояние создаётся лениво при первом `!LUA run`, память берётся из статического пула 24 КБ (`LuaPool`, без malloc), скрипты читаются из LittleFS потоком, лимит выполнения — 2000 мс через `lua_sethook`. Глобальная таблица `kernel` даёт `sys`/`log`/`fs`/`hw`/`gpio`/`net`/`config`/`applets`; из `config` видны только несекретные ключи.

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
| `console` | `write`, `read` (F407: USART2 и SWD-мост; H743: USB CDC), `set_mute` (глушит логи на консоли), `boot_command` (`!BOOT`) |

Новые таблицы и поля добавляются только в конец структур, поэтому код, собранный с прежним заголовком, сохраняет раскладку. Поле `console` появилось в ABI 4: модуль, которому оно нужно, должен собираться с этим заголовком.

---

## Консоль оператора: встроенный компонент `uart`

Протокол строк (`!PING`, `!LS`, `!PUT`, …) по-прежнему отделён от ядра, но собирается вместе с прошивкой: `AppletComponent` вызывает точку входа модуля при старте сервисов и регистрирует имя `uart` в таблице загрузчика, поэтому для остальных апплетов он выглядит как обычный запущенный апплет. Он опрашивает буферы приёма каждые 10 мс и передаёт байты в `UartLoader`. На F407 каналы консоли — USART2 и SWD-мост, на H743 — USB CDC. Их обслуживает один и тот же разбор.

```mermaid
sequenceDiagram
    participant PC as tools/uart_upload.py
    participant Bridge as Консоль: USART2, SWD-мост или USB CDC
    participant Kernel as KernelConsoleApi
    participant Uart as uart (10 мс)
    participant Loader as UartLoader

    PC->>Bridge: !PING\n
    Uart->>Kernel: read(buf, 64)
    Kernel-->>Uart: байты консоли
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
| `!LUA [run <path>\|stop\|status]` | Запуск Lua-сценария, сброс состояния или статус пула и последнего запуска |
| `!WIFI [status\|connect\|disconnect]` | Состояние netlink и Wi-Fi (`ready`, `ssid`, `rssi`, `ip`, `baud`, счётчики) или управление подключением C3 |
| `!REBOOT` | Перезагрузка через 100 мс |

Ограничения:
* `!STOP uart` отклоняется: консоль — встроенный компонент, таблица апплетов отказывает в выгрузке (`built-in component`). Для перезапуска — `!REBOOT`.
* При остановке компонента во время передачи файла `deinit` обрабатывает `!ABORT`, чтобы не оставить открытый недописанный файл.
* **USART2 RX на плате F407 не отвечает** (проверить разводку PA3, см. ниже). На F407 рабочий канал — SWD-мост. На H743 консоль работает через USB CDC на разъёме USB-C.

## Сценарии Lua

Встроенный Lua 5.4.7 запускает файлы с `/flash` (по умолчанию) или `/fs` под консолью. Сценарий — обычный исходник Lua; `print` пишет в лог ядра под тегом `lua`.

```lua
print("uptime", kernel.sys.uptime_s())
kernel.fs.write("flash:hello.txt", "ok")
kernel.gpio.set("led", 1)
kernel.log.info("lua", "board " .. kernel.hw.board().chip)
for _, app in ipairs(kernel.applets.list()) do
    kernel.log.info("lua", app.name .. "=" .. app.state)
end
```

* `!LUA run <path>` — выполнить `flash:<path>` или `sd:<path>` (префикс необязателен). Скрипт до 16 КБ, `fs.read` — до 16 КБ, `fs.write` — до 32 КБ; успех — `!OK <path> <мс>`, ошибка — `!ERR <причина>`.
* `!LUA status` — загружено ли состояние, занято/пик/размер пула, число запусков и последний результат. `!LUA stop` освобождает состояние и пул.
* Лимит выполнения — 2000 мс (`lua_sethook`); зависший скрипт прерывается с ошибкой `script exceeded 2000 ms`.
* Библиотеки: `base`, `coroutine`, `table`, `string`, `math`, `utf8`. `io`, `os`, `package`, `debug`, `dofile`, `loadfile` недоступны.
* Таблица `kernel`: `sys` (`now_ms`, `uptime_s`, `metrics`, `reboot`), `log` (`debug/info/warn/error`), `fs` (`read/write/list/exists/remove/usage`), `hw` (`led`, `board`), `gpio` (`get/set/lines`, только именованная линия `led`), `net` (`up/ip/status`), `config.get` (только несекретные ключи: SSID и IoT-идентификаторы, без паролей и токенов), `applets` (`list/state/start/stop`; `stop("uart")` отклоняется).
* Память — статический пул 24 КБ в `.bss` (`LuaPool`, без malloc); состояние создаётся при первом запуске и живёт до `!LUA stop` или перезагрузки.
* Сборка без интерпретатора: `-DLUA_SUPPORT=OFF`; команда `!LUA` тогда отвечает `!ERR lua unavailable`.

## Консоль по RPC: `rpc`

Та же команда, что у `uart`, но вход — RPC-метод **`cmd`** с параметром `line`. `iot` пересылает строку в экспорт `rpc.v1`, а ответ консоли приходит в поле `data.text`. Например, `cmd {"line": "APPS"}` возвращает `!OK http=running,…`. `rpc` — встроенный компонент по требованию: его код лежит в прошивке, а слот загрузчика стартует и останавливается через `load`/`unload`.

* Разрешены команды, которые завершаются за один вызов: `PING`, `LS`, `APPS`, `START`, `STOP`, `BOOT`.
* Отклоняются с `!ERR command not allowed over RPC`: `PUT`, `D`, `END`, `ABORT`, `RM` (передача файлов) и `REBOOT`. Для перезагрузки есть RPC `reboot`.
* **Установка апплета по RPC.** Действия `install-begin`, `install-chunk`, `install-end`, `install-abort` принимаются, но возвращают `501 applets are built into firmware; update by flashing the core`: апплеты резидентны, устанавливать и обновлять их по сети нечего. Контракт и коды ошибок: [`docs/iot-platform-applets-spec.md`](docs/iot-platform-applets-spec.md), раздел 3.5.
* `applet` `info` отдаёт манифест и конфиг `/flash/cfg/<name>.json`, если тот не больше 512 байт.
* Нельзя остановить из консоли `rpc`, `iot`, `coap`, `mqtt`. Транспорт переключается RPC `applet` `transport.set` (ответ `scheduled`, hot-switch ~400 мс). `stop`/`start` для `mqtt`/`coap` → `409 use transport.set`. Консольный `START` неактивного транспорта `iot` отменяет через 50 мс: одновременно работает только активный.
* Текст ответа обрезается до 255 байт. Если `rpc` не запущен, `cmd` отвечает кодом `503`.
* **Память.** Все апплеты резидентны в FLASH и не копируются в кучу. Lua использует отдельный статический пул 24 КБ в `.bss`; newlib-куча (8 КБ) остаётся для транзиентных нужд runtime (например, cJSON) и не участвует в загрузке кода.

---

## Загрузка и безопасный режим

Если плата уходит в перезагрузки (апплет падает при старте, зависает `app-loop`, срабатывает `IWDG`), она не должна застрять в цикле. Счётчик неудачных загрузок хранится в **backup SRAM** (`0x40024000`, 4 КБ). Он переживает программный сброс и сброс `IWDG`, но обнуляется при пропадании `VDD`.

| Событие | Результат |
| --- | --- |
| `app-loop` проработал **60 с** | Счётчик обнуляется |
| **3 нездоровые загрузки подряд** | Следующая загрузка — безопасный режим |
| Безопасный режим | Встроенные `uart`, `http`, `store`, `site` (если собраны) работают всегда. Загрузчик поднимает только `iot` — тот сам активирует выбранный транспорт; `rpc` остаётся остановленным. `apps/autostart.txt` **не перезаписывается** |
| Выход | `!BOOT normal` и перезагрузка. Режим липкий: сам он не выключается, чтобы сломанный апплет не давал цикл «3 падения → 1 удачная загрузка» |

Если `autostart.txt` отсутствует, ядро запрашивает список по умолчанию `uart`, `http`, `site`, `iot` (плюс `store`, если собран): все имена встроенные, постоянные компоненты сразу считаются запущенными, а `iot` загрузчик активирует через `load`. Апплеты, выключенные при сборке (`STORE_SUPPORT`/`SITE_SUPPORT`), в этот список не попадают.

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

**Защита от падения `uart`:** флаг `uart_loading` в backup SRAM и функции `uart_load_begin`/`uart_load_end` остались для совместимости формата записи; текущая прошивка их не вызывает, потому что `uart` встроен и не грузится образом.

```bash
python tools/uart_upload.py COM3 boot            # статус: running, sticky, unhealthy
python tools/uart_upload.py COM3 boot normal     # выйти из безопасного режима при следующем сбросе
python tools/uart_upload.py COM3 reboot
```

---

## Апплеты

### Статическая сборка и метаданные

Исходники апплетов лежат в `applets/<name>/<name>_applet.cpp`; CMake компилирует их вместе с ядром и линкует в `appcore`. Каждый модуль экспортирует `AppletModule` в секции `.applet_info`; `AppletComponent` вызывает его `init()` при старте сервисов и регистрирует имя в таблице загрузчика. Общий код (`coap_codec.cpp`, `mqtt_codec.cpp`, `mqtt_frame.cpp`, `uart_loader.cpp`) перечислен в `firmware/CMakeLists.txt`.

Образов `.app`, заголовка с релокациями и CRC в прошивке больше нет: исполняемый код и статические данные всегда находятся в FLASH. Манифесты `apps/<name>.json` на флеше могут использоваться платформой для описания и UI, но на запуск и состав прошивки не влияют.

### Жизненный цикл и связывание модулей

```mermaid
sequenceDiagram
    participant Loader as ModuleLoader
    participant Iot as iot (встроен по требованию)
    participant Coap as coap (встроен по требованию)

    Note over Loader: uart/http/store/site — постоянные builtin-слоты (RUNNING)
    Loader->>Iot: load("iot") → activate-хук → iot_applet_init(KernelApi)
    Iot->>Loader: applet.load("coap")
    Loader->>Coap: activate-хук → coap_applet_init() — код в FLASH
    Iot->>Loader: applet.get_function("coap", "coap.v1")
    Loader-->>Iot: const CoapApiV1 (код в FLASH)
    Iot->>Coap: coap.v1 connect/send
    Note over Loader: unload("coap") → deinit, слот STOPPED, APP_CHG
```

### Набор апплетов

| Апплет | Тип | Экспорт | Зависимости | Назначение |
| --- | --- | --- | --- | --- |
| `uart` | встроен (сервис) | — | — | Консоль оператора: всегда запущена, для апплетов выглядит как `uart` |
| `http` | встроен (сервис) | `http.v1` | — | HTTP/1.1-сервер: маршрутизация, `/api/status`, `/api/led/*`, `/ip`, текстовый 404. Для HTTP/1.1 соединение остаётся открытым, пока клиент не пришлёт `Connection: close` |
| `store` | встроен (сервис) | — | `http` | Потоковая запись `PUT /flash/<path>`, `PUT /fs/<path>` (`X-Upload-Token`), форматирование; выключен по умолчанию (`-DSTORE_SUPPORT=ON`) |
| `site` | встроен (сервис) | — | `http` | Статика и `.gz` из `/flash/site/`, HTML 404 (`/flash/site/404.html` или встроенная); включён по умолчанию (`-DSITE_SUPPORT=OFF` убирает). Файлы `.mp4` читаются с microSD (`/fs`), с поддержкой HTTP Range и ответа 206. Файл отдаётся кусками по 4096 байт и целиком в память не загружается |
| `coap` | встроен по требованию | `coap.v1` | — | RFC 7252 CoAP + Observe + Block1/Block2, UDP или DTLS 1.2 PSK |
| `mqtt` | встроен по требованию | `mqtt.v1` | — | MQTT 5.0 (CONNECT/PUBLISH/SUBSCRIBE/PINGREQ), TCP или TLS; выключен по умолчанию (`-DMQTT_SUPPORT=ON`) |
| `rpc` | встроен по требованию | `rpc.v1` | — | Консоль по RPC (метод `cmd`); включён по умолчанию (`-DRPC_SUPPORT=OFF` убирает) |
| `iot` | встроен по требованию | — | `coap` или `mqtt` (выбирается во время работы) | Клиент Cogitor IoT v1: телеметрия (10 с), NTP, логи, атрибуты, RPC |

«Встроен по требованию» — слот публикуется остановленным; `load()` вызывает точку входа модуля, `unload()` — `deinit`. Код всех восьми имён живёт в FLASH: ни образов, ни их копий в куче нет.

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

### Карта памяти STM32H743VIT6 (`ld/STM32H743VI.ld`)

| Область | Адрес | Размер | Содержимое |
| --- | --- | ---: | --- |
| **Flash (код ядра)** | `0x08000000` | 1920 КиБ | Ядро и встроенные апплеты |
| **Flash (CONFIG)** | `0x081E0000` | 128 КиБ | Последний сектор: `DeviceSecrets` и `FlashConfig` |
| **AXI SRAM** | `0x24000000` | 512 КиБ | `.data`, `.bss`, DMA, куча |
| **DTCM**, в скрипте называется `CCMRAM` | `0x20000000` | 128 КиБ | Буферы, доступные только процессору; на F407 они лежат в CCMRAM |

SRAM1/2/3 (288 КиБ) и SRAM4 (64 КиБ) в этом скрипте не используются. Внешняя память H743 — W25Q64 на QUADSPI, 8 МиБ, LittleFS `/flash`.

### Карта памяти STM32F407VET6 (`ld/STM32F407VE.ld`)

| Область | Адрес | Размер | Содержимое |
| --- | --- | ---: | --- |
| **Flash (код ядра)** | `0x08000000` | 384 КБ | Ядро `appcore`: драйверы, `kernel::rtos`, LittleFS, mbedTLS (PSK + X.509/ECDSA), `KernelRuntime`, `boot_guard`, общий сетевой код, все восемь встроенных компонентов (`uart`, `http`, `store`, `site`, `rpc`, `iot`, `coap`, `mqtt`) и Lua 5.4.7. Около **366 КБ (95%)** (`.text` + `.data`) |
| **Flash (сектор 7)** | `0x08060000` | 128 КБ | `DeviceSecrets` + `FlashConfig` (CRC-32): Wi-Fi, IoT-креды, настройки |
| **Main SRAM (DMA)** | `0x20000000` | 128 КБ | Куча (8 КБ) для транзиентных нужд runtime, пул Lua (24 КБ), стеки `app-loop` (16 КБ) и `net-driver` (8 КБ), DMA-кольцо 16 КБ, буфер SWD-моста |
| **CCMRAM (non-DMA)** | `0x10000000` | 64 КБ | Пул mbedTLS (20 КБ), `g_lwip_net`, LittleFS, `KernelTlsSession`, `ModuleLoader`/`EventLoop`, пулы lwIP (`PBUF_POOL`, PCB/TCP_SEG/ARP); занято около 58 КБ (90%) |
| **Backup SRAM** | `0x40024000` | 4 КБ | Счётчик загрузок и флаги `boot_guard` (безопасный режим, `uart_loading`) |

### Файловые системы

```text
Внешняя flash, LittleFS → /flash/
F407: W25Q16, 2 МБ, SPI1
H743: W25Q64, 8 МиБ, QUADSPI
├── apps/
│   ├── autostart.txt      # список апплетов автозапуска
│   └── <name>.json        # манифесты метаданных и properties для iot-platform
├── cfg/
│   └── iot.json           # настройки апплета iot (logsEnabled, logLevel)
└── site/                  # HTML и картинки для встроенного site

microSD (SDIO, LittleFS → /fs/)   # опционально: -DSDCARD_SUPPORT=ON; на h743-debug включено
├── boot.txt               # счётчик загрузок платы
└── site/fireplace.mp4     # исходный ролик, 30708261 байт; отдаётся по /fireplace.mp4
```

`tools/publish_site.py` записывает на внешнюю flash HTML и картинки и пропускает `.mp4`. Ролик загружается на карту:

```powershell
python tools/upload.py <ip> site/fireplace.mp4 site/fireplace.mp4 --area card
```

Главная страница называет плату `stm32h7 · esp32-c3`. Элемент `<video>` использует `src=/fireplace.mp4` с `autoplay`, `loop` и `playsinline`, без атрибута `controls`.

Сценарии Lua можно держать в любом каталоге `/flash` или `/fs`; путь передаётся в `!LUA run`.

### Подключение периферии

| Периферия | Пины STM32 | Назначение |
| --- | --- | --- |
| ESP32-C3 (netlink) | UART: PB10 (TX), PB11 (RX); SPI: PB12 (CS), PB13 (SCK), PB14 (MISO), PC3 (MOSI); READY: PC0 → C3 GPIO10 | Мост 802.3 в Wi-Fi. UART: 460800 → 4.67 Мбод с OVER8, DMA. SPI: slave SPI2, mode 0, клокирование по уровню READY. Частота задаётся `NETLINK_SPI_CLOCK_HZ`; исходное значение по умолчанию 5 МГц, последний SPI-клок стенда H743 и C3 был 4 МГц. Сейчас стенд собран на UART, после handshake линия 4666667 бод |
| Консоль F407 (USART2) | PA2 (TX), PA3 (RX) | Логи и встроенная консоль `uart`, 115200 бод. TX работает; RX на текущей плате не отвечает |
| Консоль H743 (USB-C CDC) | PA11 (D−), PA12 (D+) | Логи и команды консоли через USB CDC. Копия вывода доступна в кольце SWD-лога |
| W25Q16 на F407 (SPI1) | PA15 (CS), PB3 (SCK), PB4 (MISO), PB5 (MOSI) | Внешняя флеш 2 МБ (`/flash/`) |
| W25Q64 на H743 (QUADSPI) | QUADSPI | Внешняя флеш 8 МиБ (`/flash/`) |
| microSD (SDIO) | PC8–PC12, PD2 | Карта памяти (`/fs/`), 4-битная шина, 12 МГц; опционально, `-DSDCARD_SUPPORT=ON` |
| LED / heartbeat | PA1 / PD12 на F407; PA1 / PE1 на H743 | Управляемый LED / системный пульс. На H743 PD12 занят QUADSPI IO1 |
| SWD | PA13 (SWDIO), PA14 (SWCLK) | Прошивка, отладка и журнал по SWD |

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
* Физический канал **хоста** (STM32) выбирается через `-DNETLINK_TRANSPORT=uart` (по умолчанию) или `spi`. Образ моста ESP32-C3 dual-listen: слушает оба PHY и блокируется на том, по которому пришёл HELLO (SPI предпочтительнее UART). Сборки `uart`/`spi` на STM32 по-прежнему взаимоисключающие.
* Поддержка microSD (SDIO) выключена по умолчанию: `-DSDCARD_SUPPORT=ON` собирает стек SDIO и монтирует `/fs`. Без неё `/flash` и апплеты работают как обычно, а том `/fs` просто не смонтирован.
* Lua включён по умолчанию (`LUA_SUPPORT=1`): `-DLUA_SUPPORT=OFF` убирает интерпретатор, пул 24 КБ и float-printf (Flash −~128 КБ, RAM −~25 КБ). Размер пула и лимиты задаются макросами `LUA_POOL_BYTES`, `LUA_TIMEOUT_MS`, `LUA_MAX_SCRIPT_BYTES`, `LUA_MAX_FS_READ_BYTES`, `LUA_MAX_FS_WRITE_BYTES`; значения по умолчанию — в [`firmware/src/service/lua_config.h`](firmware/src/service/lua_config.h).
* Апплеты `site`, `coap`, `iot` и `rpc` включены по умолчанию; `store` (загрузка файлов) и `mqtt` — выключены, потому что сайт уже лежит на флеше, а платформа работает через CoAP. Переключатели: `-DSTORE_SUPPORT=ON`, `-DSITE_SUPPORT=OFF`, `-DRPC_SUPPORT=OFF`, `-DMQTT_SUPPORT=ON`; выключенный апплет не линкуется, его маршруты и запись в таблице загрузчика исчезают. Соответствующие названия пропадают из autostart по умолчанию, а `iot` без `mqtt` всегда выбирает CoAP. Значения по умолчанию — в [`applets/applet_config.h`](applets/applet_config.h).

### STM32: команды из каталога таргета

```bash
cd firmware

# 1. Микроядро со всеми встроенными апплетами и Lua: build/debug/appcore.elf
cmake --preset stm32-debug
cmake --build --preset stm32-debug --target appcore

# STM32H743: build/h743-debug/appcore_h743.elf
cmake --preset h743-debug -DNETLINK_TRANSPORT=spi -DNETLINK_SPI_CLOCK_HZ=4000000
cmake --build --preset h743-debug --target appcore_h743

# 2. Запись секретов в сектор 7 Flash (один раз)
cmake --build --preset stm32-debug --target provision_secrets

# 3. Прошивка микроядра по SWD
cmake --build --preset stm32-debug --target flash_appcore

# 4. Из корня репозитория: запуск iot по SWD
cd ../..
python tools/uart_upload.py swd start iot
python tools/uart_upload.py swd apps

# Обновление статики по сети через встроенный store (требует UPLOAD_TOKEN):
python tools/publish_site.py <device-ip>
```

### Мост Wi-Fi (репозиторий netbridge)

Прошивка ESP32-C3 (ESP-IDF 5.5.1: Wi-Fi STA, прозрачный мост 802.3, OTA в два
слота), прошивка BW16 (RTL8720DN, AmebaD) и общий протокол netlink вынесены в
отдельный проект netbridge. Там же собираются оба моста:

```bash
# ESP32-C3 (всегда dual-listen UART+SPI, SPI prefer)
idf.py -C bridges/esp32c3/app build

# BW16 (Linux/WSL, AmebaD SDK; один PHY на образ)
BW16_TRANSPORT=uart bash bridges/bw16/build.sh
```

Прошивка подключает STM32-часть канала как компонент `netbridge::stm32`.
Локальный checkout задаётся через `-DNETBRIDGE_SOURCE_DIR=<путь>` или
переменную окружения `NETBRIDGE_SOURCE_DIR`; без него прошивка сама берёт
опубликованный репозиторий с тегом `v0.3.0` (`NETBRIDGE_GIT_URL`,
`NETBRIDGE_GIT_TAG` переопределяют адрес и версию). Компонент содержит кодек,
выбранный PHY (UART/SPI) и драйвер lwIP-интерфейса; требования к заголовкам
ядра и lwIP перечислены в его README.

UART1 моста: TX GPIO7 → PB11, RX GPIO6 ← PB10, GND общий. Канал стартует на
115200 бит/с; когда обе стороны объявляют поддержку смены скорости,
`upgrade_baud()` поднимает линию по лестнице тарифов (4.67, 4.2, 2.625 и
1.5 Мбит/с) и оставляет самый быстрый, прошедший переключение и проверку
целостности. NVS модуля хранит ssid/pass, если `WIFI_CONFIG` пришёл с флагом `SAVE`. Форматы `WIFI_STATUS`, `WIFI_SCAN`, `IF_INFO`, `STATS` и OTA зафиксированы в `netlink/net_link_proto.h` репозитория netbridge.

SPI-канал (STM32 с `-DNETLINK_TRANSPORT=spi`; мост C3 dual-listen подхватит SPI сам): C3 — SPI2 master, STM32 — SPI2 slave. C3 GPIO5 → PB12 (CS), GPIO4 → PB13 (SCK), GPIO3 → PC3 (MOSI), GPIO2 → PB14 (MISO), STM32 PC0 → C3 GPIO10 (READY), GND общий. CS на каждую DMA-транзакцию 1024 байта, остаток дополняется `0x00`. C3 клокирует, только пока его TX не пуст или READY высок (и пока SPI — активный PHY); раз в 500 мс уходит один пробный чанк, пока скан идёт. Частота — параметр сборки `NETLINK_SPI_CLOCK_HZ`, одинаковый на STM32 и на C3. Исходное значение по умолчанию — 5 МГц. Стенд STM32H743 и ESP32-C3 собран на 4 МГц: при 8 МГц загрузка `/fireplace.mp4` останавливалась на несколько секунд, а средняя скорость была ниже, чем на 4 МГц. На 4 МГц загрузка шла ровно, около 220 КБ/с. Смена скорости на SPI во время работы отключена. Поле `uart` в `/api/status` для SPI показывает заданную частоту.

### Хост-тесты (doctest + CTest)

Ядро (`EventLoop`, `ServiceManager` с `HeartbeatService` и `AppletComponent`, постоянные и стартующие по требованию встроенные слоты `ModuleLoader`, `NetMux`, политика default-netif, протокол `UartLoader`, политика безопасного режима `boot_policy`), кодеки и апплеты тестируются на хосте. Тесты netlink-кодека и политики default-netif переехали вместе с кодом в netbridge. `lua_pool_test` проверяет аллокатор, `lua_service_test` — привязки `kernel`, ошибки, лимиты и таймаут Lua. Тесты `iot` покрывают оба транспорта и переключение между ними:

```bash
cmake -S tests -B build/host-tests
cmake --build build/host-tests
ctest --test-dir build/host-tests --output-on-failure
```

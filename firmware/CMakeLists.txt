cmake_minimum_required(VERSION 3.21)

if(NOT CMAKE_TOOLCHAIN_FILE)
  message(FATAL_ERROR
    "Configure through CMakePresets.json or pass "
    "-DCMAKE_TOOLCHAIN_FILE=cmake/arm-none-eabi.cmake")
endif()

project(stm32_appcore LANGUAGES C CXX ASM)

get_filename_component(REPO_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/.." ABSOLUTE)

# Layout: this directory is the main product (the STM32 firmware). The netlink
# protocol and the STM32 end of the link live in the netbridge repository and
# are consumed as the netbridge::stm32 component; ../tests is a separate project
# with its own presets.

set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Debug CACHE STRING "" FORCE)
endif()

if(NOT APPCORE_MCU)
  set(APPCORE_MCU "STM32F407")
endif()
if(APPCORE_MCU STREQUAL "STM32H743")
  set(APPCORE_H743 ON)
  set(FW_TARGET appcore_h743)
  set(LINKER_SCRIPT ${CMAKE_CURRENT_SOURCE_DIR}/ld/STM32H743VI.ld)
else()
  set(APPCORE_H743 OFF)
  set(FW_TARGET appcore)
  set(LINKER_SCRIPT ${CMAKE_CURRENT_SOURCE_DIR}/ld/STM32F407VE.ld)
endif()

if(NOT CMAKE_OBJCOPY)
  find_program(CMAKE_OBJCOPY arm-none-eabi-objcopy REQUIRED)
endif()
if(NOT CMAKE_SIZE)
  find_program(CMAKE_SIZE arm-none-eabi-size REQUIRED)
endif()

# Common setup shared by every firmware executable in this project:
# ELF suffix, CMSIS/board includes, chip defines, warnings, link script and
# the .hex/.bin/size post-build step.
function(configure_fw_target name)
  set_target_properties(${name} PROPERTIES SUFFIX ".elf")

  if(APPCORE_H743)
    target_include_directories(${name} PRIVATE
      ${CMAKE_CURRENT_SOURCE_DIR}/cmsis/h7
      ${CMAKE_CURRENT_SOURCE_DIR}/cmsis
    )
    target_compile_definitions(${name} PRIVATE
      STM32H743xx
      HSE_VALUE=25000000U
    )
  else()
    target_include_directories(${name} PRIVATE
      ${CMAKE_CURRENT_SOURCE_DIR}/cmsis
    )
    # HSE_VALUE: 8 MHz crystal on the STM32F4xx board.
    target_compile_definitions(${name} PRIVATE
      STM32F4XX
      HSE_VALUE=8000000U
    )
  endif()

  target_compile_options(${name} PRIVATE
    -Wall
    -Wextra
    -Wshadow
    -ffunction-sections
    -fdata-sections
    $<$<COMPILE_LANGUAGE:CXX>:-fno-exceptions>
    $<$<COMPILE_LANGUAGE:CXX>:-fno-rtti>
    $<$<COMPILE_LANGUAGE:CXX>:-Wno-register>
    $<$<CONFIG:Debug>:-Og>
    $<$<CONFIG:Debug>:-g3>
    $<$<CONFIG:Release>:-O2>
    $<$<CONFIG:Release>:-g>
  )

  # Compile-time log cutoff (0=Trace, 1=Debug, 2=Info, 3=Warn, 4=Crit).
  # In Release/MinSizeRel, Trace and Debug are compiled out unless overridden.
  if(DEFINED LOG_MIN_LEVEL AND NOT LOG_MIN_LEVEL STREQUAL "")
    target_compile_definitions(${name} PRIVATE LOG_MIN_LEVEL=${LOG_MIN_LEVEL})
  else()
    target_compile_definitions(${name} PRIVATE
      $<$<OR:$<CONFIG:Release>,$<CONFIG:MinSizeRel>>:LOG_MIN_LEVEL=2>
    )
  endif()

  target_link_options(${name} PRIVATE
    -T${LINKER_SCRIPT}
    -nostartfiles
    -Wl,--gc-sections
    -Wl,--print-memory-usage
    -Wl,-Map=${CMAKE_BINARY_DIR}/${name}.map
    -specs=nano.specs
    -specs=nosys.specs
  )

  add_custom_command(TARGET ${name} POST_BUILD
    COMMAND ${CMAKE_OBJCOPY} -O ihex
            $<TARGET_FILE:${name}>
            $<TARGET_FILE_DIR:${name}>/${name}.hex
    COMMAND ${CMAKE_OBJCOPY} -O binary
            $<TARGET_FILE:${name}>
            $<TARGET_FILE_DIR:${name}>/${name}.bin
    COMMAND ${CMAKE_SIZE} $<TARGET_FILE:${name}>
    COMMENT "Generating ${name}.hex and ${name}.bin"
    VERBATIM
  )
endfunction()

#------------------------------------------------------------------------------
# netbridge: the netlink codec, the selected PHY (UART/SPI) and the lwIP netif
# driver, consumed as a component from its own repository. Point
# NETBRIDGE_SOURCE_DIR (cache or environment) at a local checkout, otherwise
# the published repository is fetched at NETBRIDGE_GIT_TAG. NETLINK_TRANSPORT
# chooses the PHY and must match the bridge image; netbridge::stm32 forwards
# the define and the sources into this target.
#------------------------------------------------------------------------------
set(NETBRIDGE_SOURCE_DIR "" CACHE PATH
    "Local netbridge checkout (used instead of fetching)")
if(NETBRIDGE_SOURCE_DIR STREQUAL "" AND NOT "$ENV{NETBRIDGE_SOURCE_DIR}" STREQUAL "")
  set(NETBRIDGE_SOURCE_DIR "$ENV{NETBRIDGE_SOURCE_DIR}")
endif()
# embed-dev layout: repo root (stm32-appcore/) sits next to netbridge/.
if(NETBRIDGE_SOURCE_DIR STREQUAL "")
  set(_NETBRIDGE_SIBLING "${CMAKE_CURRENT_LIST_DIR}/../../netbridge")
  if(EXISTS "${_NETBRIDGE_SIBLING}/CMakeLists.txt")
    set(NETBRIDGE_SOURCE_DIR "${_NETBRIDGE_SIBLING}")
  endif()
endif()
set(NETBRIDGE_GIT_URL "https://github.com/darvik80/netbridge.git" CACHE STRING
    "netbridge repository URL when NETBRIDGE_SOURCE_DIR is not set")
set(NETBRIDGE_GIT_TAG "v0.3.0" CACHE STRING "netbridge tag to fetch")
if(NETBRIDGE_SOURCE_DIR)
  add_subdirectory("${NETBRIDGE_SOURCE_DIR}" "${CMAKE_BINARY_DIR}/netbridge")
elseif(NETBRIDGE_GIT_URL)
  include(FetchContent)
  FetchContent_Declare(netbridge
    GIT_REPOSITORY "${NETBRIDGE_GIT_URL}"
    GIT_TAG        "${NETBRIDGE_GIT_TAG}")
  FetchContent_MakeAvailable(netbridge)
else()
  message(FATAL_ERROR
    "netbridge location is not set: pass -DNETBRIDGE_SOURCE_DIR=<checkout> "
    "or -DNETBRIDGE_GIT_URL=<repository> (tag ${NETBRIDGE_GIT_TAG})")
endif()

#------------------------------------------------------------------------------
# microSD (SDIO). Optional hardware: without it the firmware still mounts
# /flash and runs applets; the card volume simply stays unmounted.
#------------------------------------------------------------------------------
option(SDCARD_SUPPORT "Build the microSD (SDIO) stack and the /fs volume" OFF)
if(SDCARD_SUPPORT AND APPCORE_H743)
  message(FATAL_ERROR "SDCARD_SUPPORT is STM32F407 SDIO only; leave it off for the H743 target")
endif()
if(SDCARD_SUPPORT)
  set(SDCARD_SOURCES src/storage/sd_card.cpp src/storage/card_fs.cpp)
else()
  set(SDCARD_SOURCES "")
endif()

#------------------------------------------------------------------------------
# Lua 5.4 scripting service. On by default; turning it off drops the
# interpreter, its 24 KiB arena and the float-printf/libm additions.
#------------------------------------------------------------------------------
option(LUA_SUPPORT "Build the Lua scripting service (!LUA)" ON)

#------------------------------------------------------------------------------
# Optional resident applets. They are plain components on top of the kernel;
# dropping one removes its routes/API and its entry from the loader table, so
# autostart and the console list skip it automatically.
#------------------------------------------------------------------------------
option(STORE_SUPPORT "Build the upload/format applet (PUT /flash, POST /format)" OFF)
option(SITE_SUPPORT "Build the static site applet (GET / from /flash/site/)" ON)
option(RPC_SUPPORT "Build the RPC applet (v1/me/rpc request channel)" ON)
option(MQTT_SUPPORT "Build the MQTT transport applet (alternative to CoAP)" OFF)

#------------------------------------------------------------------------------
# Target: scmRTOS microkernel (two threads, ABI 4)
#
#   prio 0 net-driver - lwIP 2.2 raw API (NO_SYS=1), sole owner of USART3, the
#                       netlink UART to the ESP32-C3 L2 bridge, DHCP and DNS
#   prio 1 app-loop   - cooperative EventLoop hosting every applet as a firmware-
#                       resident component (uart, http, iot, coap and the
#                       optional store/site/rpc/mqtt)
#
# All applets are linked into appcore and registered in the loader table, so the
# console, autostart and RPC see them under their applet names. No application
# protocol lives in a separate image: the kernel provides drivers, LittleFS,
# mbedTLS crypto, NetMux, ModuleLoader, EventLoop and the lwIP stack via
# KernelApi (ABI 4).
#------------------------------------------------------------------------------
if(APPCORE_H743)
  if(NETLINK_TRANSPORT STREQUAL "spi")
    message(FATAL_ERROR "NETLINK_TRANSPORT=spi is not ported to STM32H743 yet; use uart")
  endif()
  set(BOARD_SOURCES
    src/board/startup_h743.c
    src/board/board_h743.cpp
    src/driver/uart_h7.cpp
    src/storage/w25q64_qspi.cpp)
else()
  set(BOARD_SOURCES
    src/board/startup_f407.c
    src/board/board_f407.cpp
    src/driver/uart_f407.cpp
    src/storage/w25q16_f407.cpp)
endif()

add_executable(${FW_TARGET}
  ${BOARD_SOURCES}
  src/board/flash_config.cpp
  src/board/device_secrets.cpp
  src/board/retarget.c
  src/main.cpp
  ${SDCARD_SOURCES}
  src/storage/lfs_volume.cpp
  src/storage/flash_fs.cpp
  src/lwip_port/lwip_port.cpp
  src/tls/mbedtls_port.cpp
  src/log.cpp
  src/kernel/event_loop.cpp
  src/kernel/module_loader.cpp
  src/kernel/boot_guard.cpp
  src/kernel/net_mux.cpp
  src/kernel/kernel_crypto.cpp
  src/kernel/kernel_runtime.cpp
  src/kernel/service_manager.cpp
  src/kernel/uart_loader.cpp
  src/web/web_router.cpp
  src/web/assets/not_found_page.cpp
  src/coap/coap_codec.cpp
  src/kernel/rtos.cpp
  src/kernel/rtos_port_cm4f.S
  src/service/led_service.cpp
  src/service/heartbeat_service.cpp
  src/service/applet_component.cpp
  ${REPO_ROOT}/applets/uart/uart_applet.cpp
  ${REPO_ROOT}/applets/http/http_applet.cpp
  ${REPO_ROOT}/applets/iot/iot_applet.cpp
  ${REPO_ROOT}/applets/coap/coap_applet.cpp
)

if(LUA_SUPPORT)
  target_sources(${FW_TARGET} PRIVATE src/service/lua_pool.cpp src/service/lua_service.cpp)
  target_compile_definitions(${FW_TARGET} PRIVATE LUA_SUPPORT=1)
  include(${REPO_ROOT}/cmake/lua.cmake)
  appcore_add_lua(${FW_TARGET})
  # Lua formats floats through snprintf; newlib-nano needs the float variant.
  target_link_options(${FW_TARGET} PRIVATE -u _printf_float)
  target_link_libraries(${FW_TARGET} PRIVATE m)
else()
  target_compile_definitions(${FW_TARGET} PRIVATE LUA_SUPPORT=0)
endif()

if(STORE_SUPPORT)
  target_sources(${FW_TARGET} PRIVATE ${REPO_ROOT}/applets/store/store_applet.cpp)
  set_source_files_properties(${REPO_ROOT}/applets/store/store_applet.cpp PROPERTIES
    COMPILE_DEFINITIONS APPLET_MODULE_SYMBOL=store_applet_info)
  target_compile_definitions(${FW_TARGET} PRIVATE STORE_SUPPORT=1)
else()
  target_compile_definitions(${FW_TARGET} PRIVATE STORE_SUPPORT=0)
endif()

if(SITE_SUPPORT)
  target_sources(${FW_TARGET} PRIVATE ${REPO_ROOT}/applets/site/site_applet.cpp)
  set_source_files_properties(${REPO_ROOT}/applets/site/site_applet.cpp PROPERTIES
    COMPILE_DEFINITIONS APPLET_MODULE_SYMBOL=site_applet_info)
  target_compile_definitions(${FW_TARGET} PRIVATE SITE_SUPPORT=1)
else()
  target_compile_definitions(${FW_TARGET} PRIVATE SITE_SUPPORT=0)
endif()

if(RPC_SUPPORT)
  target_sources(${FW_TARGET} PRIVATE ${REPO_ROOT}/applets/rpc/rpc_applet.cpp)
  set_source_files_properties(${REPO_ROOT}/applets/rpc/rpc_applet.cpp PROPERTIES
    COMPILE_DEFINITIONS APPLET_MODULE_SYMBOL=rpc_applet_info)
  target_compile_definitions(${FW_TARGET} PRIVATE RPC_SUPPORT=1)
else()
  target_compile_definitions(${FW_TARGET} PRIVATE RPC_SUPPORT=0)
endif()

if(MQTT_SUPPORT)
  target_sources(${FW_TARGET} PRIVATE
    ${REPO_ROOT}/applets/mqtt/mqtt_applet.cpp
    src/mqtt/mqtt_codec.cpp
    src/mqtt/mqtt_frame.cpp)
  set_source_files_properties(${REPO_ROOT}/applets/mqtt/mqtt_applet.cpp PROPERTIES
    COMPILE_DEFINITIONS APPLET_MODULE_SYMBOL=mqtt_applet_info)
  target_compile_definitions(${FW_TARGET} PRIVATE MQTT_SUPPORT=1)
else()
  target_compile_definitions(${FW_TARGET} PRIVATE MQTT_SUPPORT=0)
endif()

configure_fw_target(${FW_TARGET})
target_link_libraries(${FW_TARGET} PRIVATE netbridge::stm32)

# Every applet is a firmware-resident component. The descriptor symbol differs
# from the applet-image symbol (applet_info) so both source layouts can coexist.
set_source_files_properties(${REPO_ROOT}/applets/uart/uart_applet.cpp PROPERTIES
  COMPILE_DEFINITIONS APPLET_MODULE_SYMBOL=uart_applet_info)
set_source_files_properties(${REPO_ROOT}/applets/http/http_applet.cpp PROPERTIES
  COMPILE_DEFINITIONS APPLET_MODULE_SYMBOL=http_applet_info)
set_source_files_properties(${REPO_ROOT}/applets/iot/iot_applet.cpp PROPERTIES
  COMPILE_DEFINITIONS APPLET_MODULE_SYMBOL=iot_applet_info)
set_source_files_properties(${REPO_ROOT}/applets/coap/coap_applet.cpp PROPERTIES
  COMPILE_DEFINITIONS APPLET_MODULE_SYMBOL=coap_applet_info)

if(SDCARD_SUPPORT)
  target_compile_definitions(${FW_TARGET} PRIVATE SDCARD_SUPPORT=1)
else()
  target_compile_definitions(${FW_TARGET} PRIVATE SDCARD_SUPPORT=0)
endif()

#------------------------------------------------------------------------------
# mbedTLS 3.6 (third_party/mbedtls): DTLS 1.2 PSK for CoAPS (:5684) and,
# when the MQTT applet is built, TLS 1.2 ECDHE-ECDSA + X.509 server
# verification for MQTTS (:8883). Configuration: src/tls/mbedtls_config.h,
# which follows MQTT_SUPPORT. Only the library sources the configuration uses
# are listed; the rest of the library is not built.
# Upstream: mbedtls-3.6.8 (Apache-2.0 OR GPL-2.0-or-later, see LICENSE).
#------------------------------------------------------------------------------
set(MBEDTLS_DIR ${REPO_ROOT}/third_party/mbedtls)
set(MBEDTLS_SOURCES
  ${MBEDTLS_DIR}/library/aes.c
  ${MBEDTLS_DIR}/library/ccm.c
  ${MBEDTLS_DIR}/library/cipher.c
  ${MBEDTLS_DIR}/library/cipher_wrap.c
  ${MBEDTLS_DIR}/library/constant_time.c
  ${MBEDTLS_DIR}/library/ctr_drbg.c
  ${MBEDTLS_DIR}/library/entropy.c
  ${MBEDTLS_DIR}/library/entropy_poll.c
  ${MBEDTLS_DIR}/library/error.c
  ${MBEDTLS_DIR}/library/md.c
  ${MBEDTLS_DIR}/library/memory_buffer_alloc.c
  ${MBEDTLS_DIR}/library/platform.c
  ${MBEDTLS_DIR}/library/platform_util.c
  ${MBEDTLS_DIR}/library/sha256.c
  ${MBEDTLS_DIR}/library/ssl_ciphersuites.c
  ${MBEDTLS_DIR}/library/ssl_client.c
  ${MBEDTLS_DIR}/library/ssl_msg.c
  ${MBEDTLS_DIR}/library/ssl_tls.c
  ${MBEDTLS_DIR}/library/ssl_tls12_client.c
)
if(MQTT_SUPPORT)
  list(APPEND MBEDTLS_SOURCES
    ${MBEDTLS_DIR}/library/asn1parse.c
    ${MBEDTLS_DIR}/library/asn1write.c
    ${MBEDTLS_DIR}/library/base64.c
    ${MBEDTLS_DIR}/library/bignum.c
    ${MBEDTLS_DIR}/library/bignum_core.c
    ${MBEDTLS_DIR}/library/bignum_mod.c
    ${MBEDTLS_DIR}/library/bignum_mod_raw.c
    ${MBEDTLS_DIR}/library/ecdh.c
    ${MBEDTLS_DIR}/library/ecdsa.c
    ${MBEDTLS_DIR}/library/ecp.c
    ${MBEDTLS_DIR}/library/ecp_curves.c
    ${MBEDTLS_DIR}/library/gcm.c
    ${MBEDTLS_DIR}/library/oid.c
    ${MBEDTLS_DIR}/library/pem.c
    ${MBEDTLS_DIR}/library/pk.c
    ${MBEDTLS_DIR}/library/pk_ecc.c
    ${MBEDTLS_DIR}/library/pk_wrap.c
    ${MBEDTLS_DIR}/library/pkparse.c
    ${MBEDTLS_DIR}/library/x509.c
    ${MBEDTLS_DIR}/library/x509_crt.c
  )
endif()
target_sources(${FW_TARGET} PRIVATE ${MBEDTLS_SOURCES})
target_include_directories(${FW_TARGET} PRIVATE
  ${MBEDTLS_DIR}/include
  ${MBEDTLS_DIR}/library
)
target_compile_definitions(${FW_TARGET} PRIVATE MBEDTLS_CONFIG_FILE="tls/mbedtls_config.h")

#------------------------------------------------------------------------------
# lwIP 2.2.0 (third_party/lwip, BSD-3-Clause) with NO_SYS=1 and the raw API.
# Configuration: src/lwip_port/lwipopts.h; compiler glue: arch/cc.h.
# Only the modules the two-netif bridge needs are built: IPv4 + ARP + TCP + UDP
# + DHCP + DNS + ICMP, no sockets, netconn, PPP, IPv6, IGMP, autoip or reassembly.
#------------------------------------------------------------------------------
set(LWIP_DIR ${REPO_ROOT}/third_party/lwip)
set(LWIP_SOURCES
  ${LWIP_DIR}/src/core/init.c
  ${LWIP_DIR}/src/core/def.c
  ${LWIP_DIR}/src/core/dns.c
  ${LWIP_DIR}/src/core/inet_chksum.c
  ${LWIP_DIR}/src/core/ip.c
  ${LWIP_DIR}/src/core/mem.c
  ${LWIP_DIR}/src/core/memp.c
  ${LWIP_DIR}/src/core/netif.c
  ${LWIP_DIR}/src/core/pbuf.c
  ${LWIP_DIR}/src/core/raw.c
  ${LWIP_DIR}/src/core/stats.c
  ${LWIP_DIR}/src/core/sys.c
  ${LWIP_DIR}/src/core/tcp.c
  ${LWIP_DIR}/src/core/tcp_in.c
  ${LWIP_DIR}/src/core/tcp_out.c
  ${LWIP_DIR}/src/core/timeouts.c
  ${LWIP_DIR}/src/core/udp.c
  ${LWIP_DIR}/src/core/ipv4/dhcp.c
  ${LWIP_DIR}/src/core/ipv4/etharp.c
  ${LWIP_DIR}/src/core/ipv4/icmp.c
  ${LWIP_DIR}/src/core/ipv4/ip4.c
  ${LWIP_DIR}/src/core/ipv4/ip4_addr.c
  ${LWIP_DIR}/src/netif/ethernet.c
)
target_sources(${FW_TARGET} PRIVATE ${LWIP_SOURCES})
target_include_directories(${FW_TARGET} PRIVATE
  ${LWIP_DIR}/src/include
  ${CMAKE_CURRENT_SOURCE_DIR}/src/lwip_port
)
set_source_files_properties(${LWIP_SOURCES} PROPERTIES COMPILE_OPTIONS "-Wno-unused-parameter")

#------------------------------------------------------------------------------
# LittleFS 2.11.3 (third_party/littlefs, BSD-3-Clause) for the W25Q16 and
# microSD filesystems. Built without malloc: every buffer is a member of
# storage/lfs_volume.h. Error and debug printing is compiled out, so the library
# needs no stdio.
#------------------------------------------------------------------------------
set(LFS_DIR ${REPO_ROOT}/third_party/littlefs)
target_sources(${FW_TARGET} PRIVATE ${LFS_DIR}/lfs.c ${LFS_DIR}/lfs_util.c)
target_include_directories(${FW_TARGET} PRIVATE ${LFS_DIR})
target_compile_definitions(${FW_TARGET} PRIVATE
  LFS_NO_MALLOC LFS_NO_DEBUG LFS_NO_WARN LFS_NO_ERROR)
set_source_files_properties(${LFS_DIR}/lfs.c PROPERTIES COMPILE_OPTIONS -Wno-shadow)

# Project-level RTOS config headers (src/) plus the kernel/port headers.
target_include_directories(${FW_TARGET} PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/src
  ${REPO_ROOT}/applets                   # applet_util.h for the resident uart component
  ${REPO_ROOT}/third_party/etl/include   # ETL replaces std; src/etl_profile.h is picked up first
)

# The global OS objects (processes, event flags, mutex, kernel) have C++ static
# constructors, so this image gets a .init_array table. The linker script keeps
# it in FLASH, but its write flag makes ld mark that LOAD segment RWE and warn.
# That is benign on Cortex-M (no MMU/NX; flash is not writable at runtime), so
# silence just this warning for the RTOS image.
target_link_options(${FW_TARGET} PRIVATE -Wl,--no-warn-rwx-segments)

#------------------------------------------------------------------------------
#------------------------------------------------------------------------------
# Wi-Fi and Cogitor IoT credentials (appcore only).
#
# They are NOT compiled into the firmware. The image carries none; the values
# are written to the device's Flash credentials block by the provision_secrets
# target (tools/provision_secrets.ps1), after the image is flashed.
# Supply them like the toolchain paths, via CMakeUserPresets.json environment,
# .env (CLion) or -D. The cache keeps them only in the local build directory.
#------------------------------------------------------------------------------
set(WIFI_SSID "" CACHE STRING "Wi-Fi access point SSID (provision_secrets)")
set(WIFI_PASS "" CACHE STRING "Wi-Fi access point password (provision_secrets)")
if(WIFI_SSID STREQUAL "" AND NOT "$ENV{WIFI_SSID}" STREQUAL "")
  set(WIFI_SSID "$ENV{WIFI_SSID}")
endif()
if(WIFI_PASS STREQUAL "" AND NOT "$ENV{WIFI_PASS}" STREQUAL "")
  set(WIFI_PASS "$ENV{WIFI_PASS}")
endif()

foreach(_var IOT_HOST IOT_PRODUCT IOT_DEVICE IOT_TOKEN)
  set(${_var} "" CACHE STRING "Cogitor IoT ${_var} (provision_secrets)")
  if(${_var} STREQUAL "" AND NOT "$ENV{${_var}}" STREQUAL "")
    set(${_var} "$ENV{${_var}}")
  endif()
endforeach()

foreach(_var IOT_COAP_DTLS IOT_MQTT_TLS IOT_TLS IOT_TOPIC_SHORT IOT_LOG_UPLOAD)
  set(${_var} "" CACHE STRING "Cogitor IoT ${_var}")
  if(${_var} STREQUAL "" AND NOT "$ENV{${_var}}" STREQUAL "")
    set(${_var} "$ENV{${_var}}")
  endif()
  if(NOT ${_var} STREQUAL "")
    target_compile_definitions(${FW_TARGET} PRIVATE ${_var}_VALUE=${${_var}})
  endif()
endforeach()

# Shared secret for HTTP PUT /fs/<path> (microSD upload, tools/upload.py). Empty disables
# uploads. Unlike the Wi-Fi/IoT values it is compiled into the image: anyone holding the
# .bin can read it. Use a random alphanumeric string, not a password you reuse elsewhere.
set(UPLOAD_TOKEN "" CACHE STRING "HTTP PUT /fs upload token (empty disables uploads)")
if(UPLOAD_TOKEN STREQUAL "" AND NOT "$ENV{UPLOAD_TOKEN}" STREQUAL "")
  set(UPLOAD_TOKEN "$ENV{UPLOAD_TOKEN}")
endif()
target_compile_definitions(${FW_TARGET} PRIVATE "WEB_UPLOAD_TOKEN=\"${UPLOAD_TOKEN}\"")

#------------------------------------------------------------------------------
# Optional "build + flash" targets via OpenOCD.
#
# Selecting e.g. `flash_appcore` and building it first rebuilds that image
# (DEPENDS), then programs the board over SWD and resets it. Works the same from
# CLion (target dropdown -> Build) and from the console:
#   cmake --build build/debug --target flash_appcore
#
# OPENOCD_PATH (from -D or the environment, e.g. a CLion .env) may be EITHER the
# openocd executable itself OR a directory to search (its bin/ is checked too);
# with neither set we fall back to `openocd` on PATH. No machine-specific path
# is hardcoded. If OpenOCD is not found the flash_* targets are not created.
#------------------------------------------------------------------------------
set(_openocd_hints "")
set(_openocd_direct "")
# embed-dev/tools shared OpenOCD (also reachable via D:\tools junction).
list(APPEND _openocd_hints
  "${CMAKE_CURRENT_LIST_DIR}/../../tools/xpack-openocd-0.12.0-7"
  "${CMAKE_CURRENT_LIST_DIR}/../../tools/xpack-openocd-0.12.0-7/bin")
foreach(_h ${OPENOCD_PATH} "$ENV{OPENOCD_PATH}")
  if(NOT _h)
    continue()
  endif()
  file(TO_CMAKE_PATH "${_h}" _h)   # normalize backslashes from a Windows .env
  list(APPEND _openocd_hints "${_h}")
  # A hint pointing straight at an existing file is the executable itself.
  if(NOT _openocd_direct AND EXISTS "${_h}" AND NOT IS_DIRECTORY "${_h}")
    set(_openocd_direct "${_h}")
  endif()
endforeach()

if(_openocd_direct)
  set(OPENOCD_EXECUTABLE "${_openocd_direct}")
else()
  find_program(OPENOCD_EXECUTABLE
    NAMES openocd
    HINTS ${_openocd_hints}
    PATH_SUFFIXES bin
  )
endif()

if(OPENOCD_EXECUTABLE)
  message(STATUS "OpenOCD: ${OPENOCD_EXECUTABLE} (flash_* targets enabled)")

  # ST-Link over SWD + STM32F4x target. Override with -DOPENOCD_BOARD_ARGS=...
  # (semicolon-separated list) for a different probe/board.
  if(APPCORE_H743)
    set(_openocd_board_default "-f;interface/stlink.cfg;-f;target/stm32h7x_dual_bank.cfg")
  else()
    set(_openocd_board_default "-f;interface/stlink.cfg;-f;target/stm32f4x.cfg")
  endif()
  set(OPENOCD_BOARD_ARGS "${_openocd_board_default}"
      CACHE STRING "OpenOCD interface/target arguments used by flash_* targets")

  foreach(fw_target ${FW_TARGET})
    add_custom_target(flash_${fw_target}
      COMMAND ${OPENOCD_EXECUTABLE} ${OPENOCD_BOARD_ARGS}
              -c "program $<TARGET_FILE:${fw_target}> verify reset exit"
      DEPENDS ${fw_target}
      USES_TERMINAL
      COMMENT "Flashing ${fw_target} via OpenOCD"
      VERBATIM
    )
  endforeach()
else()
  message(STATUS
    "OpenOCD not found - flash_* targets disabled. "
    "Set -DOPENOCD_PATH=<dir containing bin/openocd> or put openocd on PATH.")
endif()

#------------------------------------------------------------------------------
# provision_secrets: writes the Wi-Fi/IoT credentials block to device Flash
# (Sector 7, 0x08060000) with OpenOCD. Run after flash_appcore.
# Values are written at configure time to build/.../provision_secrets.env and
# read by the script, so they never appear on a command line (ninja echoes
# failing command lines). Only defined when OpenOCD is available.
#------------------------------------------------------------------------------
if(OPENOCD_EXECUTABLE)
  if(APPCORE_H743)
    set(PROV_BLOCK_ADDRESS "0x081E0000")
  else()
    set(PROV_BLOCK_ADDRESS "0x08060000")
  endif()
  set(_prov_values "${CMAKE_BINARY_DIR}/provision_secrets.env")
  file(WRITE "${_prov_values}"
    "PROV_WIFI_SSID=${WIFI_SSID}\n"
    "PROV_WIFI_PASS=${WIFI_PASS}\n"
    "PROV_IOT_HOST=${IOT_HOST}\n"
    "PROV_IOT_PRODUCT=${IOT_PRODUCT}\n"
    "PROV_IOT_DEVICE=${IOT_DEVICE}\n"
    "PROV_IOT_TOKEN=${IOT_TOKEN}\n")

  add_custom_target(provision_secrets
    COMMAND powershell -NoProfile -ExecutionPolicy Bypass
            -File "${REPO_ROOT}/tools/provision_secrets.ps1"
            -ValuesFile "${_prov_values}"
            -OpenOcd "${OPENOCD_EXECUTABLE}"
            -BoardArgs "${OPENOCD_BOARD_ARGS}"
            -OutBin "${CMAKE_BINARY_DIR}/secrets.bin"
            -BlockAddress "${PROV_BLOCK_ADDRESS}"
    USES_TERMINAL
    COMMENT "Writing Wi-Fi/IoT credentials to device Flash (sector 7)"
    VERBATIM
  )
endif()

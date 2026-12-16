cmake_minimum_required(VERSION 3.21)

#------------------------------------------------------------------------------
# Repository-wide build entry.
#
# The repository holds two builds that cannot share one CMake tree: the STM32
# firmware needs arm-none-eabi, and the host tests need the machine compiler.
# This project orchestrates them: each sub-build keeps its own CMakeLists.txt
# and presets, and the targets here drive them from the repository root.
#
#   cmake --preset default
#   cmake --build --preset default            # firmware + host tests
#   cmake --build build --target firmware     # STM32 only
#   cmake --build build --target stm32-flash  # firmware + SWD flash
#   cmake --build build --target stm32-provision  # Wi-Fi/IoT block to Flash
#   cmake --build build --target host-tests   # host tests build
#   cmake --build build --target host-test-run
#
# The Wi-Fi bridges (ESP32-C3, BW16) live in the netbridge repository and are
# built from there; the firmware consumes netbridge::stm32 (see
# firmware/CMakeLists.txt, NETBRIDGE_SOURCE_DIR).
#
# Sub-builds are configured on every invocation so that preset and credential
# changes (CMakeUserPresets.json, .env) are picked up without a manual clean.
#------------------------------------------------------------------------------

project(stm32_appcore LANGUAGES NONE)

get_filename_component(REPO_ROOT "${CMAKE_CURRENT_SOURCE_DIR}" ABSOLUTE)

option(BUILD_FIRMWARE "Build the STM32 firmware" ON)
option(BUILD_HOST_TESTS "Build the host unit tests" ON)

# One physical link per bench: the UART and the SPI firmware cannot run at the
# same time, so the firmware and the bridge image use this single value.
set(NETLINK_TRANSPORT "uart" CACHE STRING
    "netlink physical link for the STM32 and the bridge: uart or spi")
if(NOT NETLINK_TRANSPORT MATCHES "^(uart|spi)$")
  message(FATAL_ERROR "NETLINK_TRANSPORT must be uart or spi")
endif()

option(SDCARD_SUPPORT "Build microSD (SDIO) support into the STM32 firmware" OFF)
option(LUA_SUPPORT "Build the Lua scripting service into the STM32 firmware" ON)
option(STORE_SUPPORT "Build the upload/format applet into the STM32 firmware" OFF)
option(SITE_SUPPORT "Build the static site applet into the STM32 firmware" ON)
option(RPC_SUPPORT "Build the RPC applet into the STM32 firmware" ON)
option(MQTT_SUPPORT "Build the MQTT transport applet into the STM32 firmware" OFF)

set(STM32_PRESET stm32-debug CACHE STRING
    "Configure and build preset in firmware")

# The firmware links netbridge::stm32 from its own repository. A local checkout
# (NETBRIDGE_SOURCE_DIR) wins; otherwise the firmware fetches NETBRIDGE_GIT_TAG
# from NETBRIDGE_GIT_URL (see firmware/CMakeLists.txt).
set(NETBRIDGE_SOURCE_DIR "" CACHE PATH
    "Local netbridge checkout for the firmware component")
set(NETBRIDGE_GIT_URL "" CACHE STRING
    "netbridge repository URL when NETBRIDGE_SOURCE_DIR is empty")
set(NETBRIDGE_GIT_TAG "" CACHE STRING
    "netbridge tag to fetch when NETBRIDGE_SOURCE_DIR is empty")

# The toolchain, OpenOCD and provisioning secrets live in the per-machine
# firmware/CMakeUserPresets.json, as the environment of a preset that
# inherits the project one. Configure through that preset so the sub-build sees
# the environment; build with STM32_PRESET, which shares its binary directory.
set(_stm32_configure_preset "${STM32_PRESET}")
set(_stm32_user_presets "${REPO_ROOT}/firmware/CMakeUserPresets.json")
if(EXISTS "${_stm32_user_presets}")
  file(READ "${_stm32_user_presets}" _stm32_user_json)
  string(JSON _stm32_user_count ERROR_VARIABLE _stm32_json_err
         LENGTH "${_stm32_user_json}" configurePresets)
  if(NOT _stm32_json_err AND _stm32_user_count GREATER 0)
    math(EXPR _stm32_user_last "${_stm32_user_count} - 1")
    foreach(_i RANGE 0 ${_stm32_user_last})
      string(JSON _preset_name
             GET "${_stm32_user_json}" configurePresets ${_i} name)
      string(JSON _preset_inherits ERROR_VARIABLE _preset_inherits_err
             GET "${_stm32_user_json}" configurePresets ${_i} inherits)
      if(NOT _preset_inherits_err AND _preset_inherits STREQUAL STM32_PRESET)
        set(_stm32_configure_preset "${_preset_name}")
      endif()
    endforeach()
  endif()
endif()

# The host compiler and ninja live in the per-machine tests/CMakeUserPresets.json
# (ignored by git); prefer its host-local preset when it exists.
if(NOT DEFINED HOST_TEST_PRESET OR HOST_TEST_PRESET STREQUAL "")
  set(_host_preset host)
  if(EXISTS "${REPO_ROOT}/tests/CMakeUserPresets.json")
    file(READ "${REPO_ROOT}/tests/CMakeUserPresets.json" _host_user_presets)
    if(_host_user_presets MATCHES "\"host-local\"")
      set(_host_preset host-local)
    endif()
  endif()
  set(HOST_TEST_PRESET "${_host_preset}" CACHE STRING
      "Configure, build and test preset in tests/")
endif()
message(STATUS "Sub-build presets: stm32 configure=${_stm32_configure_preset} build=${STM32_PRESET} tests=${HOST_TEST_PRESET}")

# Pass the ninja CMake found for this project down to the sub-builds, whose
# presets neither pin a path nor rely on ninja being on PATH.
set(_make_program_args "")
if(CMAKE_MAKE_PROGRAM)
  set(_make_program_args "-DCMAKE_MAKE_PROGRAM=${CMAKE_MAKE_PROGRAM}")
endif()
set(_netlink_args "-DNETLINK_TRANSPORT=${NETLINK_TRANSPORT}")
set(_netbridge_args "")
if(NETBRIDGE_SOURCE_DIR)
  list(APPEND _netbridge_args "-DNETBRIDGE_SOURCE_DIR=${NETBRIDGE_SOURCE_DIR}")
endif()
if(NETBRIDGE_GIT_URL)
  list(APPEND _netbridge_args "-DNETBRIDGE_GIT_URL=${NETBRIDGE_GIT_URL}")
endif()
if(NETBRIDGE_GIT_TAG)
  list(APPEND _netbridge_args "-DNETBRIDGE_GIT_TAG=${NETBRIDGE_GIT_TAG}")
endif()
set(_sdcard_args "-DSDCARD_SUPPORT=${SDCARD_SUPPORT}")
set(_lua_args "-DLUA_SUPPORT=${LUA_SUPPORT}")
set(_applet_args "-DSTORE_SUPPORT=${STORE_SUPPORT}" "-DSITE_SUPPORT=${SITE_SUPPORT}"
                 "-DRPC_SUPPORT=${RPC_SUPPORT}" "-DMQTT_SUPPORT=${MQTT_SUPPORT}")

#------------------------------------------------------------------------------
# STM32 firmware (firmware)
#------------------------------------------------------------------------------
if(BUILD_FIRMWARE)
  add_custom_target(firmware
    COMMAND ${CMAKE_COMMAND} --preset ${_stm32_configure_preset} ${_make_program_args} ${_netlink_args} ${_netbridge_args} ${_sdcard_args} ${_lua_args} ${_applet_args}
    COMMAND ${CMAKE_COMMAND} --build --preset ${STM32_PRESET}
            --target appcore
    WORKING_DIRECTORY "${REPO_ROOT}/firmware"
    USES_TERMINAL
    COMMENT "STM32 firmware (configure ${_stm32_configure_preset}, build ${STM32_PRESET})"
    VERBATIM
  )

  # Flash targets exist only when OpenOCD was found at configure time, so these
  # wrappers configure first and then build the sub-project target. Flashing
  # itself still needs an explicit command from the user.
  add_custom_target(stm32-flash
    COMMAND ${CMAKE_COMMAND} --preset ${_stm32_configure_preset} ${_make_program_args} ${_netlink_args} ${_netbridge_args} ${_sdcard_args} ${_lua_args} ${_applet_args}
    COMMAND ${CMAKE_COMMAND} --build --preset ${STM32_PRESET}
            --target flash_appcore
    WORKING_DIRECTORY "${REPO_ROOT}/firmware"
    USES_TERMINAL
    COMMENT "STM32 firmware and SWD flash (OpenOCD)"
    VERBATIM
  )

  add_custom_target(stm32-provision
    COMMAND ${CMAKE_COMMAND} --preset ${_stm32_configure_preset} ${_make_program_args} ${_netlink_args} ${_netbridge_args} ${_sdcard_args} ${_lua_args} ${_applet_args}
    COMMAND ${CMAKE_COMMAND} --build --preset ${STM32_PRESET}
            --target provision_secrets
    WORKING_DIRECTORY "${REPO_ROOT}/firmware"
    USES_TERMINAL
    COMMENT "Wi-Fi/IoT credentials to device Flash (OpenOCD)"
    VERBATIM
  )
endif()

#------------------------------------------------------------------------------
# Host unit tests (tests/)
#------------------------------------------------------------------------------
if(BUILD_HOST_TESTS)
  add_custom_target(host-tests
    COMMAND ${CMAKE_COMMAND} --preset ${HOST_TEST_PRESET} ${_make_program_args}
    COMMAND ${CMAKE_COMMAND} --build --preset ${HOST_TEST_PRESET}
    WORKING_DIRECTORY "${REPO_ROOT}/tests"
    USES_TERMINAL
    COMMENT "Host unit tests (preset ${HOST_TEST_PRESET})"
    VERBATIM
  )

  add_custom_target(host-test-run
    COMMAND ${CMAKE_CTEST_COMMAND} --preset ${HOST_TEST_PRESET}
    WORKING_DIRECTORY "${REPO_ROOT}/tests"
    USES_TERMINAL
    COMMENT "Running host unit tests (preset ${HOST_TEST_PRESET})"
    VERBATIM
  )
  add_dependencies(host-test-run host-tests)

  enable_testing()
  add_test(NAME host-tests
    COMMAND ${CMAKE_CTEST_COMMAND} --preset ${HOST_TEST_PRESET}
    WORKING_DIRECTORY "${REPO_ROOT}/tests"
  )
endif()

#------------------------------------------------------------------------------
# The ESP32-C3 and BW16 bridge images are built from the netbridge repository
# (bridges/esp32c3, bridges/bw16), which also owns the shared wire protocol and
# the netbridge::stm32 component this firmware links against.
#------------------------------------------------------------------------------
message(STATUS "Wi-Fi bridges are built from netbridge; "
               "set NETBRIDGE_SOURCE_DIR for a local checkout or rely on the "
               "pinned tag (firmware/CMakeLists.txt).")

#------------------------------------------------------------------------------
# Default build: everything that is enabled.
#------------------------------------------------------------------------------
add_custom_target(everything ALL
  COMMENT "Building every repository target"
)
foreach(_t firmware host-tests)
  if(TARGET ${_t})
    add_dependencies(everything ${_t})
  endif()
endforeach()

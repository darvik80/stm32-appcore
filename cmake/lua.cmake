# Lua 5.4.7 (third_party/lua), shared by the firmware and the host tests.
#
# Only the libraries reachable from the base set are compiled: base, coroutine,
# table, string, math and utf8. io, os, package and debug are deliberately not
# built. The VM uses 32-bit numbers, a reduced C-call limit for the 8 KiB
# app-loop stack, and allocates exclusively from service/lua_pool.cpp.

get_filename_component(APPCORE_LUA_DIR "${CMAKE_CURRENT_LIST_DIR}/../third_party/lua" ABSOLUTE)

set(APPCORE_LUA_SOURCES
  ${APPCORE_LUA_DIR}/src/lapi.c
  ${APPCORE_LUA_DIR}/src/lauxlib.c
  ${APPCORE_LUA_DIR}/src/lbaselib.c
  ${APPCORE_LUA_DIR}/src/lcode.c
  ${APPCORE_LUA_DIR}/src/lcorolib.c
  ${APPCORE_LUA_DIR}/src/lctype.c
  ${APPCORE_LUA_DIR}/src/ldebug.c
  ${APPCORE_LUA_DIR}/src/ldo.c
  ${APPCORE_LUA_DIR}/src/ldump.c
  ${APPCORE_LUA_DIR}/src/lfunc.c
  ${APPCORE_LUA_DIR}/src/lgc.c
  ${APPCORE_LUA_DIR}/src/llex.c
  ${APPCORE_LUA_DIR}/src/lmathlib.c
  ${APPCORE_LUA_DIR}/src/lmem.c
  ${APPCORE_LUA_DIR}/src/lobject.c
  ${APPCORE_LUA_DIR}/src/lopcodes.c
  ${APPCORE_LUA_DIR}/src/lparser.c
  ${APPCORE_LUA_DIR}/src/lstate.c
  ${APPCORE_LUA_DIR}/src/lstring.c
  ${APPCORE_LUA_DIR}/src/lstrlib.c
  ${APPCORE_LUA_DIR}/src/ltable.c
  ${APPCORE_LUA_DIR}/src/ltablib.c
  ${APPCORE_LUA_DIR}/src/ltm.c
  ${APPCORE_LUA_DIR}/src/lundump.c
  ${APPCORE_LUA_DIR}/src/lutf8lib.c
  ${APPCORE_LUA_DIR}/src/lvm.c
  ${APPCORE_LUA_DIR}/src/lzio.c
)

function(appcore_add_lua target)
  target_sources(${target} PRIVATE ${APPCORE_LUA_SOURCES})
  target_include_directories(${target} PRIVATE ${APPCORE_LUA_DIR}/src)
  target_compile_definitions(${target} PRIVATE
    LUA_32BITS=1
    LUAI_MAXCCALLS=30
  )
  if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
    set_source_files_properties(${APPCORE_LUA_SOURCES} PROPERTIES COMPILE_OPTIONS "-w;-Os")
  endif()
endfunction()

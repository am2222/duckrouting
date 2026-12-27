# Emscripten's toolchain plus the flags DuckDB compiles each WebAssembly
# platform with (see extension-ci-tools/makefiles/duckdb_extension.Makefile).
set(_wasm_flags "-fPIC")
if("$ENV{DUCKDB_PLATFORM}" STREQUAL "wasm_mvp")
  string(APPEND _wasm_flags " -fexceptions")
else()
  string(APPEND _wasm_flags " -fwasm-exceptions")
endif()
if("$ENV{DUCKDB_PLATFORM}" STREQUAL "wasm_threads")
  string(APPEND _wasm_flags " -pthread")
endif()
set(CMAKE_C_FLAGS_INIT "${_wasm_flags}")
set(CMAKE_CXX_FLAGS_INIT "${_wasm_flags}")

if(DEFINED ENV{EMSCRIPTEN_ROOT})
  include("$ENV{EMSCRIPTEN_ROOT}/cmake/Modules/Platform/Emscripten.cmake")
else()
  include(
    "$ENV{EMSDK}/upstream/emscripten/cmake/Modules/Platform/Emscripten.cmake")
endif()

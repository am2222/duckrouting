# Replaces vcpkg's own wasm32-emscripten triplet, which compiles libraries
# without position independent code or exceptions. A DuckDB WebAssembly
# extension needs both: it is a side module, and OR-Tools backtracks with
# setjmp, which has to be compiled the same way as the DuckDB it is loaded into.
#
# DUCKDB_PLATFORM is set by DuckDB's CI to wasm_mvp, wasm_eh or wasm_threads.
# vcpkg makes it part of the cache key, so the three never share a library.
set(VCPKG_ENV_PASSTHROUGH_UNTRACKED EMSCRIPTEN_ROOT EMSDK PATH)
set(VCPKG_ENV_PASSTHROUGH DUCKDB_PLATFORM)

set(VCPKG_TARGET_ARCHITECTURE wasm32)
set(VCPKG_CRT_LINKAGE dynamic)
set(VCPKG_LIBRARY_LINKAGE static)
set(VCPKG_CMAKE_SYSTEM_NAME Emscripten)
set(VCPKG_BUILD_TYPE release)
set(VCPKG_CHAINLOAD_TOOLCHAIN_FILE
    "${CMAKE_CURRENT_LIST_DIR}/toolchains/emscripten.cmake")

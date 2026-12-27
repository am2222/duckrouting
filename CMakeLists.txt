cmake_minimum_required(VERSION 3.5)

# Set extension name here
set(TARGET_NAME duckrouting)

# Dependencies are declared in ./vcpkg.json and resolved here. The routing
# algorithms are built on the Boost Graph Library; vehicle routing on OR-Tools,
# whose port lives in ./vcpkg_ports because upstream vcpkg has none.
find_package(boost_graph REQUIRED CONFIG)
find_package(ortools REQUIRED CONFIG)

set(EXTENSION_NAME ${TARGET_NAME}_extension)
set(LOADABLE_EXTENSION_NAME ${TARGET_NAME}_loadable_extension)

project(${TARGET_NAME})

set(CMAKE_CXX_STANDARD
    "17"
    CACHE STRING "C++ standard to enforce")
set(CMAKE_CXX_STANDARD_REQUIRED ON)

include_directories(src/include)

set(EXTENSION_SOURCES
    src/duckrouting_extension.cpp
    src/function_docs.cpp
    src/edges.cpp
    src/dijkstra.cpp
    src/functions.cpp
    src/yen.cpp
    src/graph_functions.cpp
    src/spanning.cpp
    src/traversal.cpp
    src/ordering.cpp
    src/analysis.cpp
    src/flow.cpp
    src/astar.cpp
    src/tsp.cpp
    src/contraction.cpp
    src/with_points.cpp
    src/bidirectional.cpp
    src/utilities.cpp
    src/with_points_family.cpp
    src/contract_ops.cpp
    src/geometry.cpp
    src/transform.cpp
    src/trsp.cpp
    src/map_match.cpp
    src/vrp_solver.cpp
    src/vrp_input.cpp
    src/vrp.cpp)

build_static_extension(${TARGET_NAME} ${EXTENSION_SOURCES})
if(EMSCRIPTEN)
  # DuckDB links WebAssembly extensions with a command of its own, which ignores
  # target_link_libraries. Anything missing there only fails when it is called.
  # -Bsymbolic makes the libraries call their own functions directly; otherwise
  # their start-up code runs before those calls are resolved and loading fails.
  file(GLOB WASM_LIBRARIES
       "${VCPKG_INSTALLED_DIR}/${VCPKG_TARGET_TRIPLET}/lib/*.a")
  list(FILTER WASM_LIBRARIES EXCLUDE REGEX "libprotoc")
  set(DUCKDB_EXTENSION_DUCKROUTING_LINKED_LIBS -Wl,-Bsymbolic ${WASM_LIBRARIES})
endif()

build_loadable_extension(${TARGET_NAME} " " ${EXTENSION_SOURCES})

# Link Boost.Graph and OR-Tools into both the static library and the loadable
# extension
target_link_libraries(${EXTENSION_NAME} Boost::graph ortools::ortools)
target_link_libraries(${LOADABLE_EXTENSION_NAME} Boost::graph ortools::ortools)

install(
  TARGETS ${EXTENSION_NAME}
  EXPORT "${DUCKDB_EXPORT_SET}"
  LIBRARY DESTINATION "${INSTALL_LIB_DIR}"
  ARCHIVE DESTINATION "${INSTALL_LIB_DIR}")

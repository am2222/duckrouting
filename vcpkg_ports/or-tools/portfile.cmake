# Upstream vcpkg has no or-tools port. This one builds only what vehicle routing
# needs: the routing library plus CP-SAT and GLOP, which it cannot be built
# without. Every other solver is off, which also keeps the dependencies to
# permissively licensed ones.
#
# minimal-build.patch drops the Eigen requirement (only PDLP and MathOpt use it),
# a language-binding wrapper that assumes Gurobi, and the command line tools; and
# it defines M_PI on MinGW.
vcpkg_check_linkage(ONLY_STATIC_LIBRARY)

# Upstream installs its header tree with the sample and binding folders, emptied.
set(VCPKG_POLICY_ALLOW_EMPTY_FOLDERS enabled)

vcpkg_from_github(
    OUT_SOURCE_PATH SOURCE_PATH
    REPO google/or-tools
    REF "v${VERSION}"
    SHA512 9e0f0c19c9e34c1a59562d602aeaf0eb22719bdb11054bc92504b4ac3e3f71bb1e5ccd7ef86d8f973f2d32c1827326448cedab3b7fd68515512a938686786d52
    HEAD_REF main
    PATCHES minimal-build.patch
)

if(VCPKG_TARGET_IS_MINGW)
    # routing.cc has more sections than a plain object file can hold.
    string(APPEND VCPKG_C_FLAGS " -Wa,-mbig-obj")
    string(APPEND VCPKG_CXX_FLAGS " -Wa,-mbig-obj")
endif()

vcpkg_cmake_configure(
    SOURCE_PATH "${SOURCE_PATH}"
    OPTIONS
        -DBUILD_DEPS=OFF
        -DBUILD_TESTING=OFF
        -DBUILD_SAMPLES=OFF
        -DBUILD_EXAMPLES=OFF
        -DBUILD_FLATZINC=OFF
        -DBUILD_MATH_OPT=OFF
        -DUSE_COINOR=OFF
        -DUSE_CPLEX=OFF
        -DUSE_GLPK=OFF
        -DUSE_GUROBI=OFF
        -DUSE_HIGHS=OFF
        -DUSE_PDLP=OFF
        -DUSE_SCIP=OFF
        -DUSE_XPRESS=OFF
        # The host's protoc, so that cross builds do not try to run the target's.
        "-DOR_TOOLS_PROTOC_EXECUTABLE=${CURRENT_HOST_INSTALLED_DIR}/tools/protobuf/protoc${VCPKG_HOST_EXECUTABLE_SUFFIX}"
)

vcpkg_cmake_install()
vcpkg_copy_pdbs()
vcpkg_cmake_config_fixup(PACKAGE_NAME ortools CONFIG_PATH lib/cmake/ortools)

file(REMOVE_RECURSE
    "${CURRENT_PACKAGES_DIR}/debug/include"
    "${CURRENT_PACKAGES_DIR}/debug/share"
)

vcpkg_install_copyright(FILE_LIST "${SOURCE_PATH}/LICENSE")

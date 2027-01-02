cmake_minimum_required(VERSION 3.20)
project(pysafe VERSION 0.4.3 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(PYSAFE_SANITIZERS "Enable AddressSanitizer and UndefinedBehaviorSanitizer" OFF)
option(PYSAFE_NATIVE "Enable -march=native optimizations in Release" ON)

find_package(ZLIB REQUIRED)
find_package(CURL REQUIRED)

add_library(pysafe_core STATIC
    src/heap.cpp
    src/lexer.cpp
    src/parser.cpp
    src/bytecode.cpp
    src/compiler.cpp
    src/vm.cpp
    src/stdlib_modules.cpp
    src/module_loader.cpp
    src/embedded_py.cpp
    src/elf_emitter.cpp
    src/pkg_manager.cpp
    src/ffi_bridge.cpp
    src/cpyext.cpp
    src/cpyext_full.cpp
    src/cpyext_complete.cpp
)

target_include_directories(pysafe_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(pysafe_core PUBLIC ZLIB::ZLIB CURL::libcurl ffi dl)

target_compile_options(pysafe_core PRIVATE
    -Wall
    -Wextra
    -Wpedantic
    -Wno-unused-parameter
    -fno-omit-frame-pointer
)

target_compile_definitions(pysafe_core PUBLIC
    PYSAFE_BUILD_DIR="${CMAKE_BINARY_DIR}"
    PYSAFE_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}"
)

if(CMAKE_BUILD_TYPE STREQUAL "Release")
    target_compile_options(pysafe_core PRIVATE -O3)
    if(PYSAFE_NATIVE)
        target_compile_options(pysafe_core PRIVATE -march=native)
    endif()
endif()

if(PYSAFE_SANITIZERS)
    target_compile_options(pysafe_core PRIVATE -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all)
    target_link_options(pysafe_core PUBLIC -fsanitize=address,undefined)
endif()

add_executable(pysafe src/main.cpp)
target_link_libraries(pysafe PRIVATE pysafe_core)
# Export cpyext C-API symbols from the pysafe executable so dlopen'd .cpython-*.so extensions resolve them!
target_link_options(pysafe PRIVATE -rdynamic)
if(CMAKE_BUILD_TYPE STREQUAL "Release")
    target_compile_options(pysafe PRIVATE -O3)
    if(PYSAFE_NATIVE)
        target_compile_options(pysafe PRIVATE -march=native)
    endif()
endif()
if(PYSAFE_SANITIZERS)
    target_compile_options(pysafe PRIVATE -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all)
    target_link_options(pysafe PRIVATE -fsanitize=address,undefined)
endif()

# ---------------- System Installation & Packaging (RPM / DEB) ----------------
install(TARGETS pysafe RUNTIME DESTINATION bin)
install(TARGETS pysafe_core ARCHIVE DESTINATION lib/pysafe)
install(DIRECTORY src/ DESTINATION include/pysafe FILES_MATCHING PATTERN "*.hpp")
install(DIRECTORY include/ DESTINATION include/pysafe FILES_MATCHING PATTERN "*.h")
install(FILES README.md LICENSE DESTINATION share/doc/pysafe)

set(CPACK_PACKAGE_NAME "pysafe")
set(CPACK_PACKAGE_VENDOR "PySafeVM")
set(CPACK_PACKAGE_CONTACT "arcakdenizmete@users.noreply.github.com")
set(CPACK_PACKAGE_DESCRIPTION_SUMMARY "Memory-safe C++23 Python 3 compiler, VM, ELF builder, venv, pip, and FFI")
set(CPACK_PACKAGE_VERSION "${PROJECT_VERSION}")
set(CPACK_PACKAGE_RELEASE "1")
set(CPACK_PACKAGING_INSTALL_PREFIX "/usr")
set(CPACK_PACKAGE_FILE_NAME "${CPACK_PACKAGE_NAME}-${CPACK_PACKAGE_VERSION}-${CPACK_PACKAGE_RELEASE}.x86_64")

# RPM settings
set(CPACK_RPM_PACKAGE_LICENSE "Apache-2.0")
set(CPACK_RPM_PACKAGE_GROUP "Development/Languages")
set(CPACK_RPM_PACKAGE_ARCHITECTURE "x86_64")
set(CPACK_RPM_PACKAGE_REQUIRES "libcurl, zlib, libffi")
set(CPACK_RPM_PACKAGE_AUTOREQ "OFF")
set(CPACK_RPM_EXCLUDE_FROM_AUTO_FILELIST_ADDITION "/usr/lib" "/usr/include" "/usr/share/doc")

# DEB settings
set(CPACK_DEBIAN_PACKAGE_MAINTAINER "arcakdenizmete <arcakdenizmete@users.noreply.github.com>")
set(CPACK_DEBIAN_PACKAGE_SECTION "devel")
set(CPACK_DEBIAN_PACKAGE_ARCHITECTURE "amd64")
set(CPACK_DEBIAN_PACKAGE_DEPENDS "libcurl4 | libcurl4t64, zlib1g, libffi8")
set(CPACK_DEBIAN_FILE_NAME "${CPACK_PACKAGE_NAME}_${CPACK_PACKAGE_VERSION}-${CPACK_PACKAGE_RELEASE}_amd64.deb")

include(CPack)

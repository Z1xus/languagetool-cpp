cmake_minimum_required(VERSION 3.28)
project(languagetool-cpp LANGUAGES C CXX)

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
set(CMAKE_C_FLAGS_RELEASE "-O3 -march=native -flto -DNDEBUG")
set(CMAKE_CXX_FLAGS_RELEASE "-O3 -march=native -flto -DNDEBUG")

include(GNUInstallDirs)
include(FetchContent)
set(PCRE2_SUPPORT_JIT ON CACHE BOOL "" FORCE)
set(PCRE2_BUILD_PCRE2GREP OFF)
set(PCRE2_BUILD_TESTS OFF)
set(PCRE2_STATIC_PIC ON)
FetchContent_Declare(pcre2 GIT_REPOSITORY https://github.com/PCRE2Project/pcre2 GIT_TAG pcre2-10.50 GIT_SHALLOW ON EXCLUDE_FROM_ALL)
FetchContent_Declare(pugixml GIT_REPOSITORY https://github.com/zeux/pugixml GIT_TAG v1.15 GIT_SHALLOW ON EXCLUDE_FROM_ALL)
FetchContent_MakeAvailable(pcre2 pugixml)

find_package(PkgConfig REQUIRED)
pkg_check_modules(WAYLAND_CLIENT REQUIRED IMPORTED_TARGET wayland-client)
pkg_get_variable(WAYLAND_PROTOCOLS wayland-protocols pkgdatadir)
pkg_get_variable(WAYLAND_SCANNER wayland-scanner wayland_scanner)

set(DATA_CONTROL_XML ${WAYLAND_PROTOCOLS}/staging/ext-data-control/ext-data-control-v1.xml)
set(DATA_CONTROL ${CMAKE_CURRENT_BINARY_DIR}/protocols/ext-data-control-v1)
add_custom_command(
  OUTPUT ${DATA_CONTROL}.h ${DATA_CONTROL}.c
  COMMAND ${CMAKE_COMMAND} -E make_directory ${CMAKE_CURRENT_BINARY_DIR}/protocols
  COMMAND ${WAYLAND_SCANNER} client-header ${DATA_CONTROL_XML} ${DATA_CONTROL}.h
  COMMAND ${WAYLAND_SCANNER} private-code ${DATA_CONTROL_XML} ${DATA_CONTROL}.c
  DEPENDS ${DATA_CONTROL_XML})

file(GLOB ENGINE_SOURCES CONFIGURE_DEPENDS src/*.cpp)
list(FILTER ENGINE_SOURCES EXCLUDE REGEX "/(main|service|selection)\\.cpp$")
add_library(engine STATIC EXCLUDE_FROM_ALL ${ENGINE_SOURCES})
target_include_directories(engine PUBLIC src)
target_link_libraries(engine PUBLIC pcre2-8-static pugixml)
target_compile_options(engine PRIVATE -Wall -Wextra)

add_executable(languagetool src/main.cpp src/service.cpp src/selection.cpp ${DATA_CONTROL}.c ${DATA_CONTROL}.h)
target_include_directories(languagetool PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/protocols)
target_link_libraries(languagetool PRIVATE engine PkgConfig::WAYLAND_CLIENT)
target_link_options(languagetool PRIVATE $<$<CXX_COMPILER_ID:Clang>:-fuse-ld=lld>)
target_compile_options(languagetool PRIVATE $<$<COMPILE_LANGUAGE:CXX>:-Wall -Wextra>)

install(TARGETS languagetool)
install(DIRECTORY data/ DESTINATION ${CMAKE_INSTALL_DATADIR}/languagetool)
install(FILES languagetool.service DESTINATION ${CMAKE_INSTALL_DATADIR}/systemd/user)

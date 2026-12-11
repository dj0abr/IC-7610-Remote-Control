cmake_minimum_required(VERSION 3.20)
project(kmcontrol LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_AUTORCC ON)
set(CMAKE_AUTOMOC ON)

find_package(Qt5 5.15 REQUIRED COMPONENTS Core Network)
find_package(PkgConfig REQUIRED)
pkg_check_modules(FFTW REQUIRED IMPORTED_TARGET fftw3f)

set(LIQUID_ROOT "/Daten/funk/sat/QO100_Transceiver/libs" CACHE PATH "LiquidDSP installation root")
find_path(LIQUID_INCLUDE_DIR liquid.h HINTS "${LIQUID_ROOT}/include" PATH_SUFFIXES liquid)
find_library(LIQUID_LIBRARY NAMES liquid
    HINTS "${LIQUID_ROOT}/${CMAKE_SYSTEM_PROCESSOR}" "${LIQUID_ROOT}/lib")
if(NOT LIQUID_INCLUDE_DIR OR NOT LIQUID_LIBRARY)
    message(FATAL_ERROR "LiquidDSP nicht gefunden. LIQUID_ROOT oder LIQUID_INCLUDE_DIR und LIQUID_LIBRARY setzen.")
endif()

add_library(LiquidDSP UNKNOWN IMPORTED)
set_target_properties(LiquidDSP PROPERTIES
    IMPORTED_LOCATION "${LIQUID_LIBRARY}"
    INTERFACE_INCLUDE_DIRECTORIES "${LIQUID_INCLUDE_DIR}")


set(SPEEXDSP_ROOT "/Daten/funk/sat/QO100_TRX2/external/speexdsp-1.2.1" CACHE PATH "SpeexDSP bundle root")
set(SPEEXDSP_ARCHIVE "${SPEEXDSP_ROOT}/lib/linux-${CMAKE_SYSTEM_PROCESSOR}/libspeexdsp.a")
if(EXISTS "${SPEEXDSP_ARCHIVE}" AND EXISTS "${SPEEXDSP_ROOT}/include/speex/speex_preprocess.h")
    add_library(SpeexDSP STATIC IMPORTED)
    set_target_properties(SpeexDSP PROPERTIES IMPORTED_LOCATION "${SPEEXDSP_ARCHIVE}"
        INTERFACE_INCLUDE_DIRECTORIES "${SPEEXDSP_ROOT}/include" INTERFACE_LINK_LIBRARIES m)
    set(SPEEXDSP_TARGET SpeexDSP)
else()
    pkg_check_modules(SPEEXDSP REQUIRED IMPORTED_TARGET speexdsp)
    set(SPEEXDSP_TARGET PkgConfig::SPEEXDSP)
endif()

add_library(icom-lan STATIC icom-lan.cpp)
target_compile_options(icom-lan PRIVATE -Wall -Wextra -Wpedantic)

add_library(sstv-codec STATIC sstv/decoder.cpp sstv/encoder.cpp)
target_compile_options(sstv-codec PRIVATE -Wall -Wextra -Wpedantic)

find_package(libft8multi 0.3.3 CONFIG REQUIRED HINTS
    "${CMAKE_CURRENT_SOURCE_DIR}/../../libft8multi/build/install"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../../ft8/libft8multi/build/install")
add_executable(kmcontrol-backend backend.cpp adif-retention.cpp main-control.cpp spectrum.cpp rx-measurement.cpp ssb-demod.cpp
    rx-audio-filter.cpp rx-notch.cpp rtty/decoder.cpp rtty/encoder.cpp)
target_link_libraries(kmcontrol-backend PRIVATE Qt5::Core Qt5::Network PkgConfig::FFTW LiquidDSP
    ${SPEEXDSP_TARGET} icom-lan libft8multi::libft8multi sstv-codec)
target_compile_options(kmcontrol-backend PRIVATE -Wall -Wextra -Wpedantic)
if(libft8multi_VERSION VERSION_GREATER_EQUAL 0.3.5)
    target_compile_definitions(kmcontrol-backend PRIVATE KMCONTROL_FT_PARALLEL_WRAP)
endif()
if(libft8multi_VERSION VERSION_GREATER_EQUAL 0.3.6)
    target_compile_definitions(kmcontrol-backend PRIVATE KMCONTROL_FT_ANSWER_MIN_0DB)
endif()
set_target_properties(kmcontrol-backend PROPERTIES INSTALL_RPATH "$ORIGIN")

find_package(Boost 1.74 REQUIRED)
find_package(Threads REQUIRED)

add_executable(kmcontrol-web web-bridge.cpp web.qrc)
target_link_libraries(kmcontrol-web PRIVATE Qt5::Core Boost::boost Threads::Threads)
target_compile_definitions(kmcontrol-web PRIVATE BOOST_ERROR_CODE_HEADER_ONLY)
target_compile_options(kmcontrol-web PRIVATE -Wall -Wextra -Wpedantic)

install(TARGETS kmcontrol-backend kmcontrol-web RUNTIME DESTINATION .)
install(FILES "$<TARGET_FILE:libft8multi::libft8multi>" "$<TARGET_SONAME_FILE:libft8multi::libft8multi>" DESTINATION .)

include(CTest)
if(BUILD_TESTING)
    add_executable(rx-measurement-test tests/rx-measurement.cpp spectrum.cpp rx-measurement.cpp)
    target_include_directories(rx-measurement-test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
    target_link_libraries(rx-measurement-test PRIVATE Qt5::Core PkgConfig::FFTW)
    target_compile_options(rx-measurement-test PRIVATE -Wall -Wextra -Wpedantic)
    add_test(NAME rx-measurement COMMAND rx-measurement-test)
    add_executable(adif-retention-test tests/adif-retention.cpp adif-retention.cpp)
    target_link_libraries(adif-retention-test PRIVATE Qt5::Core)
    target_compile_options(adif-retention-test PRIVATE -Wall -Wextra -Wpedantic)
    add_test(NAME adif-retention COMMAND adif-retention-test)
    add_executable(iq-utc-clock-test tests/iq-utc-clock.cpp)
    target_link_libraries(iq-utc-clock-test PRIVATE libft8multi::libft8multi)
    target_compile_options(iq-utc-clock-test PRIVATE -Wall -Wextra -Wpedantic)
    add_test(NAME iq-utc-clock COMMAND iq-utc-clock-test)
    add_executable(rtty-codec-test tests/rtty-codec.cpp rtty/decoder.cpp rtty/encoder.cpp)
    target_compile_options(rtty-codec-test PRIVATE -Wall -Wextra -Wpedantic)
    add_test(NAME rtty-codec COMMAND rtty-codec-test)
    add_executable(sstv-codec-test tests/sstv-codec.cpp)
    target_include_directories(sstv-codec-test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
    target_link_libraries(sstv-codec-test PRIVATE sstv-codec Threads::Threads)
    target_compile_options(sstv-codec-test PRIVATE -Wall -Wextra -Wpedantic)
    add_test(NAME sstv-codec COMMAND sstv-codec-test)
endif()

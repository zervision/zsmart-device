# zsmart-device —— 智能识别摄像机固件（方案 B）
#
# 组合：HisiliconPipeline(采集/编码/YOLO) + RtpPushPlugin(推流到 zmedia-fusion)
#       + DetectionReportPlugin(检测坐标上报)
# 依赖：zbase + znet（来自 zmedia-fusion/libs），海思 SDK，freetype，jsoncpp。
#
# 交叉编译（在 HiSilicon 构建机上）：
#   cmake -S . -B build -DCMAKE_TOOLCHAIN_FILE=cmake/hisilicon-musl.cmake \
#         -DHISI_SDK_SOURCE=<sdk>/smp/a7_linux/source
#   cmake --build build -j

cmake_minimum_required(VERSION 3.16)
project(zsmart_device LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_C_STANDARD 99)
set(CMAKE_POSITION_INDEPENDENT_CODE OFF)

# ---------------------------------------------------------------------------
# 外部依赖根目录
# ---------------------------------------------------------------------------
set(ZSMART_LIBS_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../zmedia-fusion/libs"
    CACHE PATH "zmedia-fusion/libs (含 zbase、znet)")
set(HISI_SDK_SOURCE
    "$ENV{HOME}/Hi/hi3516cv610_1020_musl/Hi3516CV610_SDK_V1.0.2.0/smp/a7_linux/source"
    CACHE PATH "HiSilicon SDK source tree")
set(HISI_REL_INC "${HISI_SDK_SOURCE}/out/include" CACHE PATH "MPI include dir")
set(HISI_REL_LIB "${HISI_SDK_SOURCE}/out/lib" CACHE PATH "MPI library dir")
set(SENSOR0_TYPE "SC4336P_MIPI_4M_30FPS_10BIT" CACHE STRING "Sensor0 type macro")
set(SENSOR1_TYPE "SC4336P_MIPI_4M_30FPS_10BIT" CACHE STRING "Sensor1 type macro")

set(ZIPCG_DEVICE_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/devices/hisi_3516cv610")
set(FREETYPE_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/3rdpart/freetype-2.7.1")
set(JSONCPP_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/3rdpart/jsoncpp")

# ---------------------------------------------------------------------------
# 交叉编译公共 flag（仅 arm 目标；host 语法检查时跳过 -mcpu/-mfpu）
# ---------------------------------------------------------------------------
if (CMAKE_SYSTEM_PROCESSOR MATCHES "arm")
    set(ZSMART_ARCH_FLAGS
        "-mthumb -mcpu=cortex-a7 -mfloat-abi=softfp -mfpu=neon-vfpv4 -fsigned-char")
    set(CMAKE_C_FLAGS   "${CMAKE_C_FLAGS} ${ZSMART_ARCH_FLAGS}")
    set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} ${ZSMART_ARCH_FLAGS} -Wno-psabi")
endif ()

# ---------------------------------------------------------------------------
# zbase / znet（znet 的日志后端；替代原 ztk）
# ---------------------------------------------------------------------------
find_package(Threads REQUIRED)
if (EXISTS "${ZSMART_LIBS_ROOT}/zbase/CMakeLists.txt")
    add_subdirectory("${ZSMART_LIBS_ROOT}/zbase" "${CMAKE_BINARY_DIR}/zbase")
else ()
    message(FATAL_ERROR "zbase not found under ${ZSMART_LIBS_ROOT}")
endif ()
if (EXISTS "${ZSMART_LIBS_ROOT}/znet/CMakeLists.txt")
    # 统一 mbedtls：信令支持 wss://，TLS 由 znet 内置 mbedtls 提供。
    set(ZN_ENABLE_TLS ON CACHE BOOL "" FORCE)
    add_subdirectory("${ZSMART_LIBS_ROOT}/znet" "${CMAKE_BINARY_DIR}/znet")
else ()
    message(FATAL_ERROR "znet not found under ${ZSMART_LIBS_ROOT}")
endif ()
if (EXISTS "${ZSMART_LIBS_ROOT}/zjson/CMakeLists.txt")
    add_subdirectory("${ZSMART_LIBS_ROOT}/zjson" "${CMAKE_BINARY_DIR}/zjson")
else ()
    message(FATAL_ERROR "zjson not found under ${ZSMART_LIBS_ROOT}")
endif ()
if (EXISTS "${ZSMART_LIBS_ROOT}/zsignal/CMakeLists.txt")
    add_subdirectory("${ZSMART_LIBS_ROOT}/zsignal" "${CMAKE_BINARY_DIR}/zsignal")
else ()
    message(FATAL_ERROR "zsignal not found under ${ZSMART_LIBS_ROOT}")
endif ()

# ---------------------------------------------------------------------------
# freetype（预编译静态库，OSD 文字渲染）
# ---------------------------------------------------------------------------
add_library(freetype_prebuilt STATIC IMPORTED)
set_target_properties(freetype_prebuilt PROPERTIES
    IMPORTED_LOCATION "${FREETYPE_ROOT}/lib/libfreetype.a"
    INTERFACE_INCLUDE_DIRECTORIES "${FREETYPE_ROOT}/include/freetype2")

# ---------------------------------------------------------------------------
# jsoncpp（配置解析）
# ---------------------------------------------------------------------------
add_library(jsoncpp STATIC
    "${JSONCPP_ROOT}/json_reader.cpp"
    "${JSONCPP_ROOT}/json_value.cpp"
    "${JSONCPP_ROOT}/json_writer.cpp")
target_include_directories(jsoncpp PUBLIC "${JSONCPP_ROOT}")
if (NOT MSVC)
    target_compile_options(jsoncpp PRIVATE -w)
endif ()

# ---------------------------------------------------------------------------
# 设备层源文件清单（device_sources.cmake 定义 ZIPCG_DEVICE_CPP_SOURCES / SENSOR）
# ---------------------------------------------------------------------------
include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/device_sources.cmake")

# ---------------------------------------------------------------------------
# 海思 SDK 头文件 / 宏 / 链接库
# ---------------------------------------------------------------------------
if (NOT IS_DIRECTORY "${HISI_REL_INC}")
    message(WARNING "HISI_REL_INC not found: ${HISI_REL_INC} (host build only?)")
endif ()

set(HISI_COMMON_DEFINES
    NPU
    SENSOR0_TYPE=${SENSOR0_TYPE}
    SENSOR1_TYPE=${SENSOR1_TYPE}
    ${SENSOR0_TYPE}_SELECT=y
    ${SENSOR1_TYPE}_SELECT=y
    ISP_V2
    hi3516cv610
    OT_XXXX
    USER_BIT_32
    KERNEL_BIT_32
    OT_RELEASE)

set(HISI_COMMON_INCLUDES
    "${HISI_REL_INC}"
    "${HISI_REL_INC}/exp_inc"
    "${HISI_SDK_SOURCE}/osal/include"
    "${HISI_SDK_SOURCE}/../platform/securec/include"
    "${ZIPCG_DEVICE_ROOT}"
    "${ZIPCG_DEVICE_ROOT}/support"
    "${ZIPCG_DEVICE_ROOT}/sensor/common")

set(HISI_MPI_LIBS
    "${HISI_REL_LIB}/libss_mpi.a"
    "${HISI_REL_LIB}/libss_mpi_sysbind.a"
    "${HISI_REL_LIB}/libss_mpi_sysmem.a"
    "${HISI_REL_LIB}/libss_mpi_ae.a"
    "${HISI_REL_LIB}/libss_mpi_isp.a"
    "${HISI_REL_LIB}/libot_mpi_isp.a"
    "${HISI_REL_LIB}/libss_mpi_awb.a"
    "${HISI_REL_LIB}/libdehaze.a"
    "${HISI_REL_LIB}/libextend_stats.a"
    "${HISI_REL_LIB}/libdrc.a"
    "${HISI_REL_LIB}/libldci.a"
    "${HISI_REL_LIB}/libbnr.a"
    "${HISI_REL_LIB}/libcalcflicker.a"
    "${HISI_REL_LIB}/libacs.a"
    "${HISI_REL_LIB}/libir_auto.a"
    "${HISI_REL_LIB}/libss_mpi_aibnr.a"
    "${HISI_REL_LIB}/libsvp_acl.a"
    "${HISI_REL_LIB}/libprotobuf-c.a"
    "${HISI_REL_LIB}/libss_mpi_aidetect.a"
    "${HISI_REL_LIB}/libaiservice_comm.a"
    "${HISI_REL_LIB}/libss_mpi_cipher.a"
    "${HISI_REL_LIB}/libot_osal.a"
    "${HISI_REL_LIB}/libss_mpi_audio.a"
    "${HISI_REL_LIB}/libss_mpi_audio_adp.a"
    "${HISI_REL_LIB}/libvoice_engine.a"
    "${HISI_REL_LIB}/libaac_enc.a"
    "${HISI_REL_LIB}/libaac_dec.a"
    "${HISI_REL_LIB}/libaac_comm.a"
    "${HISI_REL_LIB}/libdnvqe.a"
    "${HISI_REL_LIB}/libaac_sbr_enc.a"
    "${HISI_REL_LIB}/libaac_sbr_dec.a"
    "${HISI_REL_LIB}/libupvqe.a"
    "${HISI_REL_LIB}/libsecurec.a"
    "${HISI_REL_LIB}/libsns_sc4336p.a")
foreach (_sns IN ITEMS gc4023 sc431hai sc450ai sc500ai os04d10)
    if (EXISTS "${HISI_REL_LIB}/libsns_${_sns}.a")
        list(APPEND HISI_MPI_LIBS "${HISI_REL_LIB}/libsns_${_sns}.a")
    endif ()
endforeach ()

# ---------------------------------------------------------------------------
# 可执行文件
# ---------------------------------------------------------------------------
add_executable(zsmart-device
    src/app/main.cpp
    src/core/application.cpp
    src/media/detection_source.cpp
    src/media/gop_cache.cpp
    src/media/media_frame.cpp
    src/media/media_source.cpp
    src/config/runtime_config.cpp
    src/transport/rtp_push_plugin.cpp
    src/transport/local_engine_push.cpp
    src/transport/detection_report.cpp
    src/transport/ps_muxer.cpp
    src/transport/rtp_packetizer.cpp
    src/transport/udp_sender.cpp
    src/signaling/signaling_plugin.cpp
    src/event/rules.cpp
    src/event/alarm_rule_plugin.cpp
    src/web/http_server.cpp
    src/web/config_api.cpp
    device_adapter/src/ai_stream_publisher.cpp
    device_adapter/src/encoded_frame.cpp
    device_adapter/src/encoded_stream_channel.cpp
    device_adapter/src/hisilicon_pipeline.cpp
    ${ZIPCG_DEVICE_CPP_SOURCES}
    ${ZIPCG_SENSOR_C_SOURCES})

target_include_directories(zsmart-device PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/device_adapter/include"
    ${HISI_COMMON_INCLUDES}
    "${FREETYPE_ROOT}/include/freetype2")

target_compile_definitions(zsmart-device PRIVATE ${HISI_COMMON_DEFINES})
target_compile_options(zsmart-device PRIVATE
    -Wall -Wno-unused-parameter -Wno-missing-field-initializers
    -ffunction-sections -fdata-sections -fstack-protector-strong -Os
    -include stddef.h
    $<$<COMPILE_LANGUAGE:CXX>:-Wno-reorder>)

target_link_libraries(zsmart-device PRIVATE
    -Wl,--start-group
    ${HISI_MPI_LIBS}
    freetype_prebuilt
    znet
    zsignal
    zjson
    jsoncpp
    -Wl,--end-group
    Threads::Threads
    pthread dl rt m)

target_link_options(zsmart-device PRIVATE
    -static -Wl,--gc-sections
    -Wl,-Map,$<TARGET_FILE_DIR:zsmart-device>/zsmart-device.map)

message(STATUS "ZIPCG_DEVICE_ROOT=${ZIPCG_DEVICE_ROOT}")
message(STATUS "HISI_REL_INC=${HISI_REL_INC}")
message(STATUS "HISI_REL_LIB=${HISI_REL_LIB}")
message(STATUS "ZSMART_LIBS_ROOT=${ZSMART_LIBS_ROOT}")

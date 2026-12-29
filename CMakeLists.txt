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

cmake_minimum_required(VERSION 3.20)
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
# SDK 路径：优先环境变量 HISI_SDK_SOURCE，其次默认构建机路径。
if (DEFINED ENV{HISI_SDK_SOURCE} AND NOT "$ENV{HISI_SDK_SOURCE}" STREQUAL "")
    set(_ZSMART_DEFAULT_HISI_SDK "$ENV{HISI_SDK_SOURCE}")
else ()
    set(_ZSMART_DEFAULT_HISI_SDK
        "$ENV{HOME}/Hi/hi3516cv610_1020_musl/Hi3516CV610_SDK_V1.0.2.0/smp/a7_linux/source")
endif ()
set(HISI_SDK_SOURCE "${_ZSMART_DEFAULT_HISI_SDK}"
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

# ---------------------------------------------------------------------------
# 媒体引擎 SDK（进程内集成 zmedia-fusion）
#
# 设计：把 zmedia-fusion 当“库”同进程集成——SoC 流水线 → MediaSource →
#       zms 入站（zms_live_ingest_input_*）→ 引擎内置 WHIP 客户端推到云端。
#       不再有 RTP-PS 本地回路，也不再有独立 zmedia-fusion 进程。
#
# 依赖：先在 zmedia-fusion 用 cmake/toolchains/hisilicon-arm32-musl.cmake
#       构建出 libzms.so + libznet.so + libzbase.so + 模块 .so（webrtc/storage…）。
#   共享库 libzms/libznet/libzbase 随程序部署；zsignal/cjson 用静态库。
# ---------------------------------------------------------------------------
set(MEDIA_FUSION_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../zmedia-fusion"
    CACHE PATH "zmedia-fusion 仓库根（进程内媒体引擎 SDK 来源）")
set(ZMS_SDK_BIN "${MEDIA_FUSION_ROOT}/build/arm32/bin"
    CACHE PATH "zms 共享库目录（libzms/libznet/libzbase.so + modules/）")
set(ZMS_SDK_STATIC "${MEDIA_FUSION_ROOT}/build/arm32/_libs"
    CACHE PATH "zsignal/cjson 静态库目录")

foreach(_lib zms znet zbase)
    if (NOT EXISTS "${ZMS_SDK_BIN}/lib${_lib}.so")
        message(FATAL_ERROR "缺少 lib${_lib}.so：请先在 ${MEDIA_FUSION_ROOT} 构建 arm32 媒体引擎")
    endif ()
endforeach ()
foreach(_a "${ZMS_SDK_STATIC}/zsignal/libzsignal.a" "${ZMS_SDK_STATIC}/cjson/libcjson.a")
    if (NOT EXISTS "${_a}")
        message(FATAL_ERROR "缺少静态库 ${_a}")
    endif ()
endforeach ()

# 媒体引擎头文件（zms/*、zn/*、zbase）。
set(ZMS_SDK_INCLUDES
    "${MEDIA_FUSION_ROOT}/media/include"
    "${MEDIA_FUSION_ROOT}/libs/znet/include"
    "${MEDIA_FUSION_ROOT}/libs/zbase/include"
    "${MEDIA_FUSION_ROOT}/libs/zsignal/include"
    "${MEDIA_FUSION_ROOT}/3rdparty/cjson")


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
# 厂商 scene_auto（IQ 画质参数下发 + 动态调优，源码已随仓库存档）
#
# 源码拷贝自 Hi3516CV610 SDK sample（license 头保留），存于仓库
# devices/hisi_3516cv610/scene/，不再依赖 SDK sample 目录：
#   core/   ot_scene.c / ot_scene_setparam.c / scene_setparam_inner.c
#   sample/ scene_loadparam.c
#   common/ ot_confaccess.c
# 由 devices/hisi_3516cv610/dev_scene_iq.cpp 调用：
#   ot_scene_create_param → ot_scene_init → ot_scene_set_scene_mode → resume
# 参数文件在 etc/iq/<sensor_name>/（config_cfgaccess_hd.ini 等）。
# ---------------------------------------------------------------------------
set(ZIPCG_SCENE_ROOT "${ZIPCG_DEVICE_ROOT}/scene")
set(ZIPCG_SDK_SCENE_SOURCES
    "${ZIPCG_SCENE_ROOT}/core/ot_scene.c"
    "${ZIPCG_SCENE_ROOT}/core/ot_scene_setparam.c"
    "${ZIPCG_SCENE_ROOT}/core/scene_setparam_inner.c"
    "${ZIPCG_SCENE_ROOT}/sample/scene_loadparam.c"
    "${ZIPCG_SCENE_ROOT}/common/ot_confaccess.c")
list(APPEND HISI_COMMON_INCLUDES
    "${ZIPCG_SCENE_ROOT}/include"
    "${ZIPCG_SCENE_ROOT}/core"
    "${ZIPCG_SCENE_ROOT}/sample"
    "${ZIPCG_SCENE_ROOT}/common")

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
    src/config/config_json.cpp
    src/config/config_parse.cpp
    src/config/config_normalize.cpp
    src/config/config_validate.cpp
    src/config/config_legacy.cpp
    src/config/config_apply.cpp
    src/transport/media_fusion_engine.cpp
    src/transport/media_fusion_feeder_plugin.cpp
    src/transport/device_ops_plugin.cpp
    src/transport/media_fusion_bridge.cpp
    src/transport/detection_report.cpp
    src/transport/udp_sender.cpp
    src/signaling/signaling_plugin.cpp
    src/event/rules.cpp
    src/event/alarm_rule_plugin.cpp
    src/event/record_event_plugin.cpp
    src/web/http_server.cpp
    src/web/config_api.cpp
    src/web/config_secrets.cpp
    src/record/record_controller.cpp
    src/system/time_sync.cpp
    src/system/sound_tone.cpp
    device_adapter/src/ai_stream_publisher.cpp
    device_adapter/src/encoded_frame.cpp
    device_adapter/src/encoded_stream_channel.cpp
    device_adapter/src/device_factory.cpp
    device_adapter/src/hisilicon_pipeline.cpp
    ${ZIPCG_DEVICE_CPP_SOURCES}
    ${ZIPCG_SENSOR_C_SOURCES}
    ${ZIPCG_SDK_SCENE_SOURCES})

target_include_directories(zsmart-device PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/device_adapter/include"
    ${HISI_COMMON_INCLUDES}
    ${ZMS_SDK_INCLUDES}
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
    "${ZMS_SDK_BIN}/libzms.so"
    "${ZMS_SDK_BIN}/libznet.so"
    "${ZMS_SDK_BIN}/libzbase.so"
    "${ZMS_SDK_STATIC}/zsignal/libzsignal.a"
    "${ZMS_SDK_STATIC}/cjson/libcjson.a"
    jsoncpp
    -Wl,--end-group
    Threads::Threads
    pthread dl rt m)

# 进程内媒体引擎是共享库 + 运行时 .so 模块：不再整包静态链接。
# 部署时把 libzms/libznet/libzbase.so 及 modules/ 放到程序旁（RPATH=$ORIGIN/lib）。
set_target_properties(zsmart-device PROPERTIES
    BUILD_RPATH "$ORIGIN/lib"
    INSTALL_RPATH "$ORIGIN/lib")
target_link_options(zsmart-device PRIVATE
    -Wl,--gc-sections
    -static-libstdc++ -static-libgcc
    -Wl,-Map,$<TARGET_FILE_DIR:zsmart-device>/zsmart-device.map)

message(STATUS "ZIPCG_DEVICE_ROOT=${ZIPCG_DEVICE_ROOT}")
message(STATUS "HISI_REL_INC=${HISI_REL_INC}")
message(STATUS "HISI_REL_LIB=${HISI_REL_LIB}")
message(STATUS "ZSMART_LIBS_ROOT=${ZSMART_LIBS_ROOT}")

# ---------------------------------------------------------------------------
# host 单元测试（纯逻辑，不需要海思 SDK；通常直接 cmake -S tests -B build-host-tests）
# ---------------------------------------------------------------------------
option(ZSMART_BUILD_TESTS "构建单元测试" OFF)
if (ZSMART_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif ()

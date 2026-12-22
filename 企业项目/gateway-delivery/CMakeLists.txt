cmake_minimum_required(VERSION 3.20)
project(stm32f407_gateway_phase1 C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

add_library(gateway_core
    App/Core/gw_crc.c
    App/Core/gw_data_model.c
    App/Core/gw_offline_store.c
    App/Core/gw_v3_protocol.c
    App/Core/gw_log.c
    App/Core/gw_assert.c
)

target_include_directories(gateway_core PUBLIC App/Inc)

# OTA 纯逻辑模块：不依赖 HAL/FreeRTOS，可在 PC 上直接单元测试。
add_library(gateway_ota
    App/Core/gw_crc.c
    App/Core/gw_sha256.c
    App/Core/gw_ota_protocol.c
    App/Core/gw_ota_metadata.c
    App/Core/gw_ota_manager.c
    App/Core/gw_ota_transport.c
    App/Core/gw_ota_storage.c
    App/Core/gw_ota_recovery.c
)

target_include_directories(gateway_ota PUBLIC App/Inc Shared)

enable_testing()

add_executable(test_crc tests/pc/test_crc.c)
target_link_libraries(test_crc PRIVATE gateway_core)
add_test(NAME crc COMMAND test_crc)

add_executable(test_data_model tests/pc/test_data_model.c)
target_link_libraries(test_data_model PRIVATE gateway_core)
add_test(NAME data_model COMMAND test_data_model)

add_executable(test_v3_protocol tests/pc/test_v3_protocol.c)
target_link_libraries(test_v3_protocol PRIVATE gateway_core)
add_test(NAME v3_protocol COMMAND test_v3_protocol)

add_executable(test_offline_store tests/pc/test_offline_store.c)
target_link_libraries(test_offline_store PRIVATE gateway_core)
add_test(NAME offline_store COMMAND test_offline_store)

add_executable(test_ext_sram_contract
    tests/pc/test_ext_sram_contract.c
    App/Drivers/bsp_ext_sram.c
)
target_include_directories(test_ext_sram_contract PRIVATE App/Inc)
target_compile_definitions(test_ext_sram_contract PRIVATE GW_HOST_TEST=1)
add_test(NAME ext_sram_contract COMMAND test_ext_sram_contract)

add_executable(test_inmp441_decode
    tests/pc/test_inmp441_decode.c
    App/Drivers/gw_inmp441_decode.c
)
target_include_directories(test_inmp441_decode PRIVATE App/Inc)
add_test(NAME inmp441_decode COMMAND test_inmp441_decode)

add_executable(test_audio_ring tests/pc/test_audio_ring.c App/Services/audio_ring.c)
target_include_directories(test_audio_ring PRIVATE App/Inc)
add_test(NAME audio_ring COMMAND test_audio_ring)

add_executable(test_audio_block_pool
    tests/pc/test_audio_block_pool.c
    App/Services/audio_block_pool.c
)
target_include_directories(test_audio_block_pool PRIVATE App/Inc)
target_compile_definitions(test_audio_block_pool PRIVATE GW_HOST_TEST=1)
add_test(NAME audio_block_pool COMMAND test_audio_block_pool)

add_executable(test_sha256 tests/pc/test_sha256.c)
target_link_libraries(test_sha256 PRIVATE gateway_ota)
add_test(NAME sha256 COMMAND test_sha256)

add_executable(test_ota_protocol tests/pc/test_ota_protocol.c)
target_link_libraries(test_ota_protocol PRIVATE gateway_ota)
add_test(NAME ota_protocol COMMAND test_ota_protocol)

add_executable(test_ota_manager tests/pc/test_ota_manager.c)
target_link_libraries(test_ota_manager PRIVATE gateway_ota)
add_test(NAME ota_manager COMMAND test_ota_manager)

add_executable(test_ota_metadata tests/pc/test_ota_metadata.c)
target_link_libraries(test_ota_metadata PRIVATE gateway_ota)
add_test(NAME ota_metadata COMMAND test_ota_metadata)

# ESP-AT 下行数据报解析：纯逻辑，无需 HAL，按长度解析二进制载荷。
add_executable(test_mqtt_rx tests/pc/test_mqtt_rx.c App/Core/gw_mqtt_rx.c)
target_include_directories(test_mqtt_rx PRIVATE App/Inc)
add_test(NAME mqtt_rx COMMAND test_mqtt_rx)

add_executable(test_ota_transport tests/pc/test_ota_transport.c)
target_link_libraries(test_ota_transport PRIVATE gateway_ota)
add_test(NAME ota_transport COMMAND test_ota_transport)

add_executable(test_ota_store tests/pc/test_ota_store.c)
target_link_libraries(test_ota_store PRIVATE gateway_ota)
add_test(NAME ota_store COMMAND test_ota_store)

add_executable(test_ota_recovery tests/pc/test_ota_recovery.c)
target_link_libraries(test_ota_recovery PRIVATE gateway_ota)
add_test(NAME ota_recovery COMMAND test_ota_recovery)

# Bootloader 安装/回滚状态机：与 Bootloader 工程编译同一份源码，因此测试通过
# 就意味着实机走的是同一条决策路径（HAL 绑定只留在 Bootloader/Core/boot_main.c）。
add_executable(test_boot_ota
    tests/pc/test_boot_ota.c
    Bootloader/Core/boot_ota.c
    Bootloader/Core/boot_vector.c
)
target_link_libraries(test_boot_ota PRIVATE gateway_ota)
target_include_directories(test_boot_ota PRIVATE Bootloader/Core)
add_test(NAME boot_ota COMMAND test_boot_ota)


# ESP8266 AT 应答解析：编译真实的 App/Core/gw_esp8266.c，只把 STM32 HAL 换成
# tests/pc/host_stm32 下的最小替身。这里锁住的是"二进制应答（MQTT CONNACK 含 0x00）
# 不得让令牌匹配失明"这条契约——现场故障就是它导致每次 MQTT 交互都超时。
add_executable(test_esp8266_at_parser
    tests/pc/test_esp8266_at_parser.c
    App/Core/gw_esp8266.c
    App/Core/gw_mqtt_rx.c
    App/Core/gw_v3_protocol.c
    App/Core/gw_crc.c
)
target_include_directories(test_esp8266_at_parser PRIVATE App/Inc tests/pc/host_stm32)
target_compile_definitions(test_esp8266_at_parser PRIVATE GW_HOST_TEST=1 GW_ESP_RX_BLOCKING_WAIT=0)
add_test(NAME esp8266_at_parser COMMAND test_esp8266_at_parser)

add_library(audio_upload_window App/Services/audio_upload_window.c)
target_include_directories(audio_upload_window PUBLIC App/Services App/Inc)
add_executable(test_audio_window tests/pc/test_audio_window.c)
target_link_libraries(test_audio_window PRIVATE audio_upload_window)
add_test(NAME audio_window COMMAND test_audio_window)
add_executable(audio_window_sim EXCLUDE_FROM_ALL tests/pc/test_window_sim.c)
target_compile_definitions(audio_window_sim PRIVATE AUW_SIMULATOR=1)
target_link_libraries(audio_window_sim PRIVATE audio_upload_window)

add_executable(test_esp8266_rx_wait tests/pc/test_esp8266_rx_wait.c App/Core/gw_esp8266.c App/Core/gw_mqtt_rx.c App/Core/gw_v3_protocol.c App/Core/gw_crc.c)
target_include_directories(test_esp8266_rx_wait PRIVATE App/Inc tests/pc/host_stm32 tests/pc/host_freertos)
target_compile_definitions(test_esp8266_rx_wait PRIVATE GW_HOST_TEST=1 GW_ESP_RX_BLOCKING_WAIT=1)
add_test(NAME esp8266_rx_wait COMMAND test_esp8266_rx_wait)
add_executable(test_oled_dirty tests/pc/test_oled_dirty.c App/Drivers/gw_ssd1306.c)
target_include_directories(test_oled_dirty PRIVATE App/Inc tests/pc/host_oled)
add_test(NAME oled_dirty COMMAND test_oled_dirty)

# The MCU links the original M4F archive; host tests compile matching CMSIS C sources.
if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
    file(GLOB_RECURSE GW_CMSIS_HOST_SOURCES CONFIGURE_DEPENDS ThirdParty/CMSIS-DSP/Source/*.c)
    add_library(gateway_signal_dsp App/Services/gw_audio_dsp.c App/Services/gw_signal_protocol.c
        tests/pc/cmsis_bitreversal_host.c ${GW_CMSIS_HOST_SOURCES})
    target_include_directories(gateway_signal_dsp PUBLIC App/Inc PRIVATE
        ThirdParty/CMSIS-DSP/Include tests/pc/host_dsp)
    target_compile_definitions(gateway_signal_dsp PRIVATE ARM_MATH_CM0)
    target_compile_options(gateway_signal_dsp PRIVATE -ffunction-sections -fdata-sections)
    add_executable(test_audio_dsp tests/pc/test_audio_dsp.c)
    target_link_libraries(test_audio_dsp PRIVATE gateway_signal_dsp m)
    target_link_options(test_audio_dsp PRIVATE -Wl,--gc-sections)
    add_test(NAME audio_dsp COMMAND test_audio_dsp)
endif()

add_executable(test_signal_protocol tests/pc/test_signal_protocol.c App/Services/gw_signal_protocol.c)
target_link_libraries(test_signal_protocol PRIVATE gateway_core)
add_test(NAME signal_protocol COMMAND test_signal_protocol)

add_library(gateway_vibration_features App/Services/gw_vibration_features.c)
target_include_directories(gateway_vibration_features PUBLIC App/Inc)
add_executable(test_vibration_features tests/pc/test_vibration_features.c)
target_link_libraries(test_vibration_features PRIVATE gateway_vibration_features)
if(NOT MSVC)
    target_link_libraries(test_vibration_features PRIVATE m)
endif()
add_test(NAME vibration_features COMMAND test_vibration_features)

add_library(gateway_signal_window App/Services/gw_signal_window.c)
target_include_directories(gateway_signal_window PUBLIC App/Inc)
target_link_libraries(gateway_signal_window PUBLIC gateway_vibration_features)
add_executable(test_signal_window tests/pc/test_signal_window.c)
target_link_libraries(test_signal_window PRIVATE gateway_signal_window)
if(NOT MSVC)
    target_link_libraries(test_signal_window PRIVATE m)
endif()
add_test(NAME signal_window COMMAND test_signal_window)

add_library(gateway_fusion_detect App/Services/gw_fusion_detect.c)
target_include_directories(gateway_fusion_detect PUBLIC App/Inc)
add_executable(test_fusion_detect tests/pc/test_fusion_detect.c)
target_link_libraries(test_fusion_detect PRIVATE gateway_fusion_detect)
if(NOT MSVC)
    target_link_libraries(test_fusion_detect PRIVATE m)
endif()
add_test(NAME fusion_detect COMMAND test_fusion_detect)

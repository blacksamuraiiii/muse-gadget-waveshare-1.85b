# Copyright (c) Meta Platforms, Inc. and affiliates.
#
# Licensed under the Apache License, Version 2.0 (the "License");
# you may not use this file except in compliance with the License.
# You may obtain a copy of the License at
#
#     http://www.apache.org/licenses/LICENSE-2.0
#
# Unless required by applicable law or agreed to in writing, software
# distributed under the License is distributed on an "AS IS" BASIS,
# WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
# See the License for the specific language governing permissions and
# limitations under the License.

# Muse: the voice companion UI that runs beside Home Link on boards with a
# display (CONFIG_MUSE_BOARD_*). Link-only builds register an empty component,
# except the Voice PE, which borrows the Hatch voice session.
#
# Requirements are resolved before Kconfig is known, so everything any board
# needs is listed unconditionally. Managed components (LVGL, codecs, BSPs) come
# from idf_component.yml, where rules keep them out of Link-only builds.
set(srcs)
set(embed)
if(CONFIG_MUSE_ENABLED)
    list(APPEND srcs
        "muse_app.c"
        "muse_board.c"
        "muse_console.c"
        "muse_state.c"
        "muse_battery.c"
        "muse_diag.c"
        "muse_rtc.c"
        # Waveshare's PCF85063A driver, unmodified. Built in here rather than as
        # its own component so the dependency set stays unchanged and the build
        # works offline - see third_party/README.md.
        "third_party/pcf85063a/pcf85063a.c"
        "muse_ui.c"
        "muse_font.c"     # the one shared CJK chain (1.5b)
        "muse_widgets.c"  # the shared back arrow / card / title (1.5g)
        "muse_audio.c"
        "muse_pmu.c"
        "muse_input.c"
        "muse_menu.c"
        "muse_voice.c"
        "muse_adpcm.c"
        "muse_settings.c"
        "muse_pet_model.c"
        "muse_pet.c"
        "muse_pet_text.c"
        "muse_interact_ui.c"
        "muse_snake.c"
        "muse_snake_ui.c"
        "muse_whackamole.c"
        "muse_whackamole_art.c"
        "muse_whackamole_ui.c"
        "muse_goldrain.c"
        "muse_goldrain_ui.c"
        "muse_breakout.c"
        "muse_breakout_ui.c"
        "muse_goldrain_coin.c"
        "muse_goldrain_sprite.c"
        "muse_imu.c"  # QMI8658 tilt for 金币雨 (waveshare/qmi8658)
        "muse_doodle.c"
        "muse_doodle_ui.c"
        "muse_doodle_sprite.c"
        "muse_mathpractice.c"
        "muse_mathpractice_ui.c"
        "muse_tictactoe.c"
        "muse_tictactoe_ui.c"
        "muse_wordcards.c"
        "muse_wordcards_ui.c"
        "muse_wordcards_audio.c"
        "muse_quiz.c"
        "muse_quiz_ui.c"
        "muse_tracing.c"
        "muse_tracing_ui.c"
        "muse_wordcards_art.c"
        "muse_wordcards_art_apple.c"
        "muse_wordcards_art_banana.c"
        "muse_wordcards_art_cherry.c"
        "muse_wordcards_art_peach.c"
        "muse_wordcards_art_cat.c"
        "muse_wordcards_art_dog.c"
        "muse_wordcards_art_bird.c"
        "muse_wordcards_art_fish.c"
        "muse_wordcards_art_bear.c"
        "muse_wordcards_art_duck.c"
        "muse_wordcards_art_frog.c"
        "muse_wordcards_art_fox.c"
        "muse_wordcards_art_balloon.c"
        "muse_wordcards_art_box.c"
        "muse_wordcards_art_bag.c"
        "muse_wordcards_art_robot.c"
        "muse_wordcards_art_cake.c"
        "muse_wordcards_art_milk.c"
        "muse_wordcards_art_bread.c"
        "muse_wordcards_art_egg.c"
        "muse_wordcards_art_coat.c"
        "muse_wordcards_art_scarf.c"
        "muse_wordcards_art_beanie.c"
        "muse_wordcards_art_sweater.c"
        "muse_wordcards_art_dance.c"
        "muse_wordcards_art_sing.c"
        "muse_wordcards_art_draw.c"
        "muse_wordcards_art_cook.c"
        "muse_main_grid_art.c"
        "muse_main_grid_art_crystal_ball.c"
        "muse_main_grid_art_cupcake.c"
        "muse_main_grid_art_spell_book.c"
        "muse_main_grid_art_gamepad.c"
        "muse_learn_art.c"
        "muse_learn_art_pencil_brush.c"
        "muse_learn_art_abacus.c"
        "muse_learn_art_headphones.c"
        "muse_jiaobei.c"
        "muse_jiaobei_ui.c"
        "muse_luckywheel.c"
        "muse_luckywheel_ui.c"
        "muse_luckywheel_art_wheel.c"
        "muse_luckywheel_art_icon.c"
        "muse_luckywheel_art_pointer.c"
        "muse_fortune_art.c"
        "muse_fortune_art_qiantong.c"
        "muse_fortune_art_jiaobei.c"
        "muse_interact_hand_rock.c"
        "muse_interact_hand_paper.c"
        "muse_interact_hand_scissors.c"
        "muse_settings_ui.c"
        "muse_alarm_ui.c"
        "muse_countdown.c"
        "muse_stopwatch.c"
        "muse_clock_ui.c"
        "muse_clock_art.c"
        "muse_clock_art_schedule.c"
        "muse_clock_art_alarm.c"
        "muse_clock_art_hourglass.c"
        "muse_clock_art_stopwatch.c"
        "muse_text.c"
        "muse_tts.c"
        "muse_sentence.c"
        "muse_audio_play.c"
        "muse_keypad.c"
        "muse_lv_mem.c"
        "muse_link.c"
        "muse_ble.c")
    if(CONFIG_MUSE_HATCH)
        list(APPEND srcs "muse_chat.c" "muse_account_api.c" "muse_chat_session.cpp")
        if(CONFIG_MUSE_MP3_SELFTEST)
            list(APPEND embed "test_reply.mp3")   # muse_hatch_mp3_selftest
        endif()
        if(CONFIG_MUSE_RESEND_NOTES)
            list(APPEND srcs "muse_resend.c")   # when a note that didn't send goes again
        endif()
    else()
        list(APPEND srcs "muse_chat_link.c")   # text replies over Link's session
    endif()
    list(APPEND srcs "muse_chat_text.c")
    # The ring page's big time: Montserrat Medium 48 px cut down to the eleven
    # glyphs it draws (digits and colon, ~4.8 KB). The full
    # lv_font_montserrat_48 face is ~128 KB (unverified) and does not fit the 4 MB app
    # slot -- enabling it made the link fail with "all app partitions are
    # too small". Regenerate with `bash tools/muse/gen_clock_font.sh`.
    list(APPEND srcs "fonts/muse_font_clock_48.c")
    if(CONFIG_MUSE_CJK_FONT)
        list(APPEND srcs "fonts/muse_font_cjk_noto_16.c")  # the one CJK face: Noto Sans SC Medium 16 px 4bpp (GB2312)
        list(APPEND srcs "fonts/muse_font_sym_16.c")       # symbol tail neither Noto nor Montserrat has (DejaVu Sans 16 px 4bpp)
        # The 语文练习 pinyin lines are A8 bitmaps, not text: the tone
        # marks drew blank through the font path (see
        # muse_tracing_pinyin_art.h). Generated by
        # tools/muse/gen_pinyin_art.py.
        list(APPEND srcs "muse_tracing_pinyin_art.c")
        # The 描红 ghost face: AR PL UKai CN (楷体) 48 px 4bpp, cut down to
        # the ten characters the trace page draws (天地人日月山川木水火,
        # ~8 KB -- 楷体 is the handwriting model, user decision 2026-11-21). A 170 px subset would be ~115.9 KB and does not fit the
        # 4 MB app slot, so the ghost is this face scaled to 170 px at
        # runtime. Regenerate with tools/muse/gen_tracing_font.sh.
        list(APPEND srcs "fonts/muse_font_tracing_kai_48_v1.c")
        # The retired predecessors (fonts/muse_font_ui_16.c, Source Han
        # level-1, and fonts/muse_font_cjk_16.c, Unifont) were deleted from
        # the tree in 1.5.1d; the flash saving came from their exclusion,
        # and regenerators tools/muse/gen_ui_font.sh / gen_cjk_font.sh stay.
    endif()
    # Your own character (tools/muse/AVATAR_RECIPE.md) stands in for the default
    # avatar when avatar/muse_pixel.c exists here; this avatar/ is gitignored. The
    # default is in avatar/ at the top of the project.
    file(GLOB custom_avatar CONFIGURE_DEPENDS "${COMPONENT_DIR}/avatar/muse_pixel.c")
    if(custom_avatar)
        message(STATUS "Custom avatar: components/muse/avatar/muse_pixel.c")
        list(APPEND srcs "avatar/muse_pixel.c")
    else()
        list(APPEND srcs "../../avatar/muse_pixel.c")
    endif()
    if(CONFIG_MUSE_BOARD_WAVESHARE_S3_175C OR CONFIG_MUSE_BOARD_WAVESHARE_S3_175)
        # One driver: the 1.75 differs only in pins (its BSP's) and its PWR key.
        list(APPEND srcs "boards/board_waveshare_s3_175c.c" "boards/muse_lcd_bands.c")
    elseif(CONFIG_MUSE_BOARD_OSTB_ECHOEAR_2ST)
        list(APPEND srcs "boards/board_ostb_echoear_2st.c")
    elseif(CONFIG_MUSE_BOARD_RETERMINAL_STICKY)
        list(APPEND srcs "boards/board_reterminal_sticky.c" "../../main/epd_ssd1677.c")
    elseif(CONFIG_MUSE_BOARD_WAVESHARE_S3_216)
        list(APPEND srcs "boards/board_waveshare_s3_216.c" "boards/muse_lcd_bands.c")
    elseif(CONFIG_MUSE_BOARD_WAVESHARE_S3_185C)
        list(APPEND srcs "boards/board_waveshare_s3_185c.c" "boards/muse_lcd_bands.c")
    elseif(CONFIG_MUSE_BOARD_ESP_MOSAICO)
        list(APPEND srcs "boards/board_esp_mosaico.c" "boards/muse_lcd_bands.c")
    elseif(CONFIG_MUSE_BOARD_AIPI)
        list(APPEND srcs "boards/board_aipi.c")
    elseif(CONFIG_MUSE_BOARD_ESPRESSIF_BOX_3)
        list(APPEND srcs "boards/board_espressif_box_3.c" "boards/box_3_microphone.c")
    elseif(CONFIG_MUSE_BOARD_WAVESHARE_C6_18)
        list(APPEND srcs "boards/board_waveshare_c6_18.c")
    elseif(CONFIG_MUSE_BOARD_WAVESHARE_C6_206)
        list(APPEND srcs "boards/board_waveshare_c6_206.c")
    elseif(CONFIG_MUSE_BOARD_SENSECAP_WATCHER)
        list(APPEND srcs "boards/board_sensecap_watcher.c" "boards/muse_lcd_bands.c")
        if(CONFIG_MUSE_WATCHER_CAMERA)
            list(APPEND srcs "boards/watcher_camera.c")
        endif()
    elseif(CONFIG_MUSE_BOARD_M5STACK_CARDPUTER_ADV)
        list(APPEND srcs "boards/board_m5stack_cardputer_adv.c")
    elseif(CONFIG_MUSE_BOARD_M5STACK_STICKS3)
        list(APPEND srcs "boards/board_m5stack_sticks3.c")
    elseif(CONFIG_MUSE_BOARD_M5STACK_STICKC_PLUS2)
        list(APPEND srcs "boards/board_m5stack_stickc_plus2.c")
    elseif(CONFIG_MUSE_BOARD_M5STACK_STOPWATCH)
        list(APPEND srcs "boards/board_m5stack_stopwatch.c" "boards/muse_lcd_bands.c")
    elseif(CONFIG_MUSE_BOARD_M5STACK_CORES3)
        list(APPEND srcs "boards/board_m5stack_cores3.c")
    elseif(CONFIG_MUSE_BOARD_M5STACK_CORE2)
        list(APPEND srcs "boards/board_m5stack_core2.c")
    elseif(CONFIG_MUSE_BOARD_FNK0104B)
        list(APPEND srcs "boards/board_fnk0104b.c")
    elseif(CONFIG_MUSE_BOARD_GUITION_JC3248W535)
        list(APPEND srcs "boards/board_guition_jc3248w535.c")
    elseif(CONFIG_MUSE_BOARD_WAVESHARE_S3_LCD7)
        list(APPEND srcs "boards/board_waveshare_s3_lcd7.c")
    elseif(CONFIG_MUSE_BOARD_WAVESHARE_S3_LCD128)
        list(APPEND srcs "boards/board_waveshare_s3_lcd128.c")
    elseif(CONFIG_MUSE_BOARD_VN_S3_183)
        list(APPEND srcs "boards/board_vn_s3_183.c")
    elseif(CONFIG_MUSE_BOARD_WAVESHARE_S3_TOUCH_LCD_185B)
        list(APPEND srcs "boards/board_waveshare_s3_touch_lcd_185b.c" "boards/muse_lcd_bands.c")
    elseif(CONFIG_MUSE_BOARD_AI_PASSPORT)
        list(APPEND srcs "boards/board_ai_passport.c")
    endif()
    if(CONFIG_MUSE_VIDEO)
        # Phone camera: decode and draw (muse_video), and the transports that feed it.
        list(APPEND srcs "muse_video.c" "muse_vdec.c" "muse_yuv.c")
        if(CONFIG_IDF_TARGET_ESP32S3)
            list(APPEND srcs "muse_yuv_pie.S")   # the S3's SIMD colour conversion
        elseif(CONFIG_IDF_TARGET_ESP32S31)
            list(APPEND srcs "muse_yuv_pie_s31.S")   # the same on the S31's SIMD (checked at first use)
        endif()
        if(CONFIG_MUSE_VIDEO_WIFI)
            list(APPEND srcs "muse_video_wifi.c" "muse_video_wire.c")
        endif()
    endif()
    # Shared core, independent of board selection. Keep it after the BSP so
    # Watcher's independently retained recovery markers keep their link order.
    if(CONFIG_MUSE_POWER_TEST)
        list(APPEND srcs "muse_power_test.c")
    endif()
    # The night recorder: Test only, and only compiled when its switch is on
    # (docs/20261023-测试版遥测设计.md §3.3). Its call sites are wrapped in the
    # same switch, so a Release image has neither the code nor the calls.
    if(CONFIG_MUSE_TELEMETRY)
        list(APPEND srcs "muse_telemetry.c")
    endif()
    # Bench current-attribution command, Test only.
    if(CONFIG_MUSE_BUILD_TEST)
        list(APPEND srcs "muse_powcfg.c")
    endif()
elseif(CONFIG_HOMEHUB_VOICE)
    # The Voice PE board uses just the Hatch voice session; the project's main/
    # voice_muse_chat.c stands in for the Muse settings, Wi-Fi and Link hooks.
    list(APPEND srcs "muse_chat.c" "muse_account_api.c" "muse_chat_session.cpp" "muse_chat_text.c" "muse_text.c")
    if(CONFIG_MUSE_MP3_SELFTEST)
        list(APPEND embed "test_reply.mp3")
    endif()
endif()

set(muse_priv_requires
    esp_timer esp_driver_usb_serial_jtag esp_psram nvs_flash esp_pm esp_event esp_netif
    bt esp-tls mbedtls esp_app_format esp_http_client
    noise_core minimp3 muse_vstream tinyh264 libvpx_vp8
    esp_lcd esp_adc esp_driver_i2s esp_driver_ledc esp_driver_spi esp_driver_uart esp_wifi
    esp_driver_pcnt efuse
    # The QMI8658 tilt sensor (waveshare/qmi8658, registry component):
    # only muse_imu.c uses it, and only the 1.85B board initialises it.
    qmi8658
    # The Sticky's microSD (CONFIG_MUSE_STICKY_SD). Requirements are resolved
    # before Kconfig values exist, so these can't depend on it; only the code does.
    fatfs esp_driver_sdspi sdmmc)
# FATFS and wear levelling carry the night recorder's CSV. Declared
# unconditionally on purpose: wrapping this in if(CONFIG_MUSE_TELEMETRY) does
# not work - the Kconfig value is not visible when idf_component_register
# propagates include paths, so the header is not found even though the source
# was added. The cost in a Release build is the two libraries' code (~20 KB of a
# 4 MB slot); the recorder's own code is still compiled only under the switch.
# tinyh264, libvpx_vp8 and camera stay in the list unconditionally: component
# requirements are resolved before Kconfig values are visible, so wrapping
# them in if(CONFIG_MUSE_VIDEO)/BOARD_* leaves a fresh video or Watcher build
# without the include paths (1.6c review B-2). The 1.85B links none of them.
list(APPEND muse_priv_requires fatfs wear_levelling camera espcoredump)

idf_component_register(
    SRCS ${srcs}
    INCLUDE_DIRS "."
    EMBED_FILES ${embed}
    LDFRAGMENTS "linker.lf"   # CONFIG_MUSE_STATIC_BUFFERS_IN_PSRAM
    WHOLE_ARCHIVE   # muse_lv_mem.c provides symbols only LVGL references
    REQUIRES esp_driver_gpio esp_driver_i2c
    PRIV_REQUIRES ${muse_priv_requires}
)

if(CONFIG_MUSE_ENABLED)
    # The UI's LVGL must be the lvgl/lvgl component, the one the fixes below
    # reach: LVGL in a component of another name stops the build
    # (cmake/lvgl_component.cmake).
    include("${COMPONENT_DIR}/../../cmake/lvgl_component.cmake")
    if(NOT CMAKE_SCRIPT_MODE_FILE AND COMMAND idf_build_get_property)
        muse_lvgl_check_component()
    endif()
    # LVGL spins forever on a failed assert unless LV_ASSERT_HANDLER is set,
    # which its Kconfig can't do. Abort, so the panic handler prints a backtrace
    # and reboots. PUBLIC reaches LVGL and every file that includes lvgl.h.
    # (LVGL 9.6 takes the header for it as LV_ASSERT_CUSTOM_INCLUDE.)
    idf_component_get_property(lvgl_lib lvgl__lvgl COMPONENT_LIB)
    target_compile_definitions(${lvgl_lib} PUBLIC
        "LV_ASSERT_USE_CUSTOM_INCLUDE=1"
        "LV_ASSERT_CUSTOM_INCLUDE=<stdlib.h>"
        "LV_ASSERT_HANDLER=abort()\;")
    # LVGL 9.6 reads outside a transformed image (cmake/lvgl_transform_fix.cmake)
    # and sizes a draw buffer in 32 bits (cmake/lvgl_draw_buf_fix.cmake).
    include("${COMPONENT_DIR}/../../cmake/lvgl_transform_fix.cmake")
    include("${COMPONENT_DIR}/../../cmake/lvgl_draw_buf_fix.cmake")
    # esp_lvgl_adapter 0.6.4's ESP32-P4 PPA bridge includes LVGL's public headers
    # from src/, which LVGL 9.6 deprecates with a #warning: keep that a warning
    # in the adapter, not an error.
    if(COMMAND idf_build_get_property)
        idf_build_get_property(_muse_components BUILD_COMPONENTS)
        if(espressif__esp_lvgl_adapter IN_LIST _muse_components)
            idf_component_get_property(_muse_adapter_lib espressif__esp_lvgl_adapter COMPONENT_LIB)
            target_compile_options(${_muse_adapter_lib} PRIVATE -Wno-error=cpp)
        endif()
    endif()
endif()

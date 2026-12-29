cmake_minimum_required(VERSION 3.20)
project(roundie_ui_host C CXX ASM)
set(CMAKE_C_STANDARD 23)
add_compile_options(-g -fsanitize=address,undefined -fno-omit-frame-pointer)
add_link_options(-fsanitize=address,undefined)
set(LV_BUILD_CONF_PATH "${CMAKE_CURRENT_SOURCE_DIR}/lv_conf.h" CACHE PATH "" FORCE)
set(CONFIG_LV_BUILD_DEMOS OFF CACHE BOOL "" FORCE)
set(CONFIG_LV_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(CONFIG_LV_USE_THORVG_INTERNAL OFF CACHE BOOL "" FORCE)
set(ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../..")
add_subdirectory("${ROOT}/managed_components/lvgl__lvgl" lvgl)
# LVGL's default font: an object library, so every executable links its objects.
add_library(roundie_fonts OBJECT "${ROOT}/components/roundie_fonts/roundie_font_14.c"
    "${ROOT}/components/roundie_fonts/roundie_font_20.c"
    "${ROOT}/components/roundie_fonts/roundie_font_28.c"
    "${ROOT}/components/roundie_fonts/roundie_font_48.c")
target_link_libraries(roundie_fonts PRIVATE lvgl)
# The watch face component as the firmware builds it; store.c hashes through
# the OpenSSL-backed PSA mock (tests/ota_mocks/psa/crypto.h).
add_library(roundie_watchface STATIC
    "${ROOT}/components/roundie_watchface/format.c"
    "${ROOT}/components/roundie_watchface/text.c"
    "${ROOT}/components/roundie_watchface/host.c"
    "${ROOT}/components/roundie_watchface/declarative.c"
    "${ROOT}/components/roundie_watchface/fallback.c"
    "${ROOT}/components/roundie_watchface/gui.c"
    "${ROOT}/components/roundie_watchface/store.c"
    "${ROOT}/components/roundie_storage/bounded_io.c")
target_compile_options(roundie_watchface PRIVATE -Wall -Wextra -Werror)
target_compile_definitions(roundie_watchface PRIVATE FACES_DIRECTORY="storage/faces")
target_include_directories(roundie_watchface PRIVATE ../elf_mocks ../ota_mocks
    "${ROOT}/components/roundie_platform/include" "${ROOT}/components/roundie_platform/idf"
    "${ROOT}/components/roundie_fonts/include" "${ROOT}/components/roundie_storage/include"
    "${ROOT}/components/roundie_watchface")
target_include_directories(roundie_watchface PUBLIC "${ROOT}/components/roundie_watchface/include"
    "${ROOT}/components/roundie_elf/include" "${ROOT}/include")
target_link_libraries(roundie_watchface PRIVATE lvgl crypto)
add_executable(ui_tests ../test_app_ui.c
    "${ROOT}/components/roundie_app_ui/bridge.c"
    "${ROOT}/components/roundie_app_ui/render.c"
    "${ROOT}/components/roundie_launcher/launcher.c"
    "${ROOT}/components/roundie_launcher/render.c"
    "${ROOT}/components/roundie_packages/format.c"
    "${ROOT}/components/roundie_elf/validate.c"
    "${ROOT}/components/roundie_elf/storage4.c"
    "${ROOT}/components/roundie_elf/power4.c"
    "${ROOT}/components/roundie_elf/power4_state.c"
    "${ROOT}/components/roundie_elf/power4_lease.c"
    "${ROOT}/components/roundie_elf/display4.c"
    "${ROOT}/components/roundie_elf/display4_state.c"
    "${ROOT}/components/roundie_elf/random4.c"
    "${ROOT}/components/roundie_elf/random4_state.c"
    "${ROOT}/components/roundie_elf/deadline4.c"
    "${ROOT}/components/roundie_elf/deadline4_state.c"
    "${ROOT}/components/roundie_elf/motion4.c"
    "${ROOT}/components/roundie_elf/motion4_state.c"
    "${ROOT}/components/roundie_elf/input4.c"
    "${ROOT}/components/roundie_elf/input4_state.c"
    "${ROOT}/components/roundie_elf/draw4.c"
    "${ROOT}/components/roundie_elf/draw4_state.c"
    "${ROOT}/components/roundie_elf/ui4.c"
    "${ROOT}/components/roundie_elf/ui4_state.c"
    "${ROOT}/components/roundie_elf/audio4.c"
    "${ROOT}/components/roundie_elf/audio4_state.c"
    "${ROOT}/components/roundie_elf/audio_in4.c"
    "${ROOT}/components/roundie_elf/audio_in4_state.c"
    "${ROOT}/examples/ui_elf/ui.c")
target_compile_options(ui_tests PRIVATE -Wall -Wextra -Werror)
# As tests/test_elf.py: small storage quotas, so the ELF regression reaches them.
target_compile_definitions(ui_tests PRIVATE CONFIG_ROUNDIE_REP4_STORAGE_QUOTA_BYTES=10000
    CONFIG_ROUNDIE_REP4_STORAGE_FILES=4)
target_include_directories(ui_tests PRIVATE ../elf_mocks "${ROOT}/components/roundie_storage/include" "${ROOT}/components/roundie_platform/include" "${ROOT}/components/roundie_platform/idf" "${ROOT}/include"
    "${ROOT}/components/roundie_fonts/include"
    "${ROOT}/components/roundie_launcher/include" "${ROOT}/components/roundie_packages/include"
    "${ROOT}/components/roundie_app_ui/include" "${ROOT}/components/roundie_elf/include"
    "${ROOT}/components/roundie_audio/include")
target_link_libraries(ui_tests PRIVATE roundie_watchface roundie_fonts lvgl m pthread crypto)
add_executable(round_tests ../test_app_round.c
    "${ROOT}/components/roundie_app_ui/bridge.c"
    "${ROOT}/components/roundie_app_ui/render.c"
    "${ROOT}/components/roundie_elf/validate.c"
    "${ROOT}/components/roundie_elf/storage4.c"
    "${ROOT}/components/roundie_elf/power4.c"
    "${ROOT}/components/roundie_elf/power4_state.c"
    "${ROOT}/components/roundie_elf/power4_lease.c"
    "${ROOT}/components/roundie_elf/display4.c"
    "${ROOT}/components/roundie_elf/display4_state.c"
    "${ROOT}/components/roundie_elf/random4.c"
    "${ROOT}/components/roundie_elf/random4_state.c"
    "${ROOT}/components/roundie_elf/deadline4.c"
    "${ROOT}/components/roundie_elf/deadline4_state.c"
    "${ROOT}/components/roundie_elf/motion4.c"
    "${ROOT}/components/roundie_elf/motion4_state.c"
    "${ROOT}/components/roundie_elf/input4.c"
    "${ROOT}/components/roundie_elf/input4_state.c"
    "${ROOT}/components/roundie_elf/draw4.c"
    "${ROOT}/components/roundie_elf/draw4_state.c"
    "${ROOT}/components/roundie_elf/ui4.c"
    "${ROOT}/components/roundie_elf/ui4_state.c"
    "${ROOT}/components/roundie_elf/audio4.c"
    "${ROOT}/components/roundie_elf/audio4_state.c"
    "${ROOT}/components/roundie_elf/audio_in4.c"
    "${ROOT}/components/roundie_elf/audio_in4_state.c"
    "${ROOT}/components/roundie_storage/bounded_io.c"
    "${ROOT}/examples/round_elf/round.c"
    "${ROOT}/examples/watch_elf/watch.c"
    "${ROOT}/examples/stopwatch_elf/stopwatch.c"
    "${ROOT}/examples/sound_elf/sound.c")
# Four example applications in one host executable: rename the others' exports.
set_source_files_properties("${ROOT}/examples/watch_elf/watch.c" PROPERTIES COMPILE_DEFINITIONS
    "rep_app_entry_v3=watch_app_entry_v3;rep_abi_metadata=watch_abi_metadata")
set_source_files_properties("${ROOT}/examples/stopwatch_elf/stopwatch.c" PROPERTIES COMPILE_DEFINITIONS
    "rep_app_entry_v3=stopwatch_app_entry_v3;rep_abi_metadata=stopwatch_abi_metadata")
set_source_files_properties("${ROOT}/examples/sound_elf/sound.c" PROPERTIES COMPILE_DEFINITIONS
    "rep_app_entry_v3=sound_app_entry_v3;rep_abi_metadata=sound_abi_metadata")
target_compile_options(round_tests PRIVATE -Wall -Wextra -Werror)
target_include_directories(round_tests PRIVATE ../elf_mocks "${ROOT}/components/roundie_storage/include" "${ROOT}/components/roundie_platform/include" "${ROOT}/components/roundie_platform/idf" "${ROOT}/include"
    "${ROOT}/components/roundie_fonts/include" "${ROOT}/components/roundie_app_ui/include" "${ROOT}/components/roundie_elf/include"
    "${ROOT}/components/roundie_audio/include")
target_link_libraries(round_tests PRIVATE roundie_fonts lvgl m pthread)
add_executable(launcher_tests ../test_launcher.c
    "${ROOT}/main/gui_diagnostics.c"
    "${ROOT}/components/roundie_launcher/launcher.c"
    "${ROOT}/components/roundie_launcher/render.c"
    "${ROOT}/components/roundie_packages/format.c")
target_compile_options(launcher_tests PRIVATE -Wall -Wextra -Werror)
target_include_directories(launcher_tests PRIVATE ../elf_mocks "${ROOT}/components/roundie_platform/include" "${ROOT}/components/roundie_platform/idf" ../gui_mocks "${ROOT}/include" "${ROOT}/main"
    "${ROOT}/components/roundie_launcher/include"
    "${ROOT}/components/roundie_packages/include"
    "${ROOT}/components/roundie_app_ui/include" "${ROOT}/components/roundie_elf/include"
    "${ROOT}/components/roundie_audio/include")
target_link_libraries(launcher_tests PRIVATE roundie_watchface roundie_fonts lvgl m pthread crypto)
add_executable(display_tests ../test_display_render.c)
target_compile_options(display_tests PRIVATE -Wall -Wextra -Werror)
target_link_libraries(display_tests PRIVATE roundie_fonts lvgl m pthread)
add_executable(watchface_tests ../test_watchface_gui.c)
target_compile_options(watchface_tests PRIVATE -Wall -Wextra -Werror)
target_include_directories(watchface_tests PRIVATE ../elf_mocks "${ROOT}/components/roundie_platform/include"
    "${ROOT}/components/roundie_platform/idf")
target_link_libraries(watchface_tests PRIVATE roundie_watchface roundie_fonts lvgl m pthread crypto)

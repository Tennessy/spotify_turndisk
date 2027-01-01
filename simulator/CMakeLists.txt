cmake_minimum_required(VERSION 3.16)
project(spotify_turndisk_sim C)

set(CMAKE_C_STANDARD 11)

set(ROOT_DIR "${CMAKE_CURRENT_SOURCE_DIR}/..")
set(LVGL_DIR "${ROOT_DIR}/managed_components/lvgl__lvgl")
set(SDL2_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party/SDL2-2.32.2")

# Tell LVGL to use our simulator lv_conf.h
set(LV_BUILD_CONF_PATH "${CMAKE_CURRENT_SOURCE_DIR}/lv_conf.h" CACHE PATH "" FORCE)
set(LV_BUILD_USE_KCONFIG OFF CACHE BOOL "" FORCE)
set(CONFIG_LV_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(CONFIG_LV_BUILD_DEMOS OFF CACHE BOOL "" FORCE)

add_subdirectory("${LVGL_DIR}" "${CMAKE_BINARY_DIR}/lvgl")

# Include SDL2 for LVGL's built-in SDL driver
target_include_directories(lvgl PUBLIC
    "${SDL2_DIR}/include"
)

add_executable(turndisk_sim
    sim_main.c
    compat/jpeg_decoder.c
    "${ROOT_DIR}/main/ui_manager.c"
)

target_include_directories(turndisk_sim PRIVATE
    compat
    "${ROOT_DIR}/main"
    "${SDL2_DIR}/include"
)

target_link_directories(turndisk_sim PRIVATE
    "${SDL2_DIR}/lib/x64"
)

target_link_libraries(turndisk_sim PRIVATE
    lvgl
    SDL2
    SDL2main
)

# Copy SDL2.dll next to the built executable
add_custom_command(TARGET turndisk_sim POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${SDL2_DIR}/lib/x64/SDL2.dll"
        "$<TARGET_FILE_DIR:turndisk_sim>/SDL2.dll"
)

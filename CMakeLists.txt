cmake_minimum_required(VERSION 3.20)
project(display_commander_test_games CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_MSVC_RUNTIME_LIBRARY MultiThreaded)

# Every shader of scene.hlsl becomes a header with an array: BoxVS -> BoxVS.h, g_BoxVS
find_program(FXC fxc REQUIRED)
foreach(shader ScreenVS FinalPS BoxVS BoxShadowVS BoxPS LoadVS PersonVS PersonShadowVS PersonPS OutlineVS OutlinePS
        BalloonVS BalloonShadowVS BalloonPS GasVS GasPS TexturePS)
  string(REGEX MATCH "..$" stage ${shader})
  string(TOLOWER ${stage} stage)
  set(header ${CMAKE_CURRENT_BINARY_DIR}/${shader}.h)
  add_custom_command(OUTPUT ${header} DEPENDS src/scene.hlsl VERBATIM
    COMMAND ${FXC} /nologo /WX /O3 /T ${stage}_5_0 /E ${shader} /Fh ${header} ${CMAKE_CURRENT_SOURCE_DIR}/src/scene.hlsl)
  list(APPEND shader_headers ${header})
endforeach()

add_executable(dx11_game WIN32 src/dx11_game.cpp src/character.cpp src/dx11_game.rc ${shader_headers})
target_include_directories(dx11_game PRIVATE ${CMAKE_CURRENT_BINARY_DIR})
target_compile_definitions(dx11_game PRIVATE UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
target_compile_options(dx11_game PRIVATE /W4 /wd4324 /utf-8)  # 4324: gaps in structs with vectors
target_link_libraries(dx11_game PRIVATE d3d11 dxgi winmm windowscodecs windowsapp)

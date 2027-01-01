# playfast_session：远程控制会话角色模块（动态加载），由统一的 playfast 启动器按子命令 `playfast session ...` 拉起。
# 约束：只依赖 SDL3 和 playfast core，不链接 Qt。
# 目前只有 Windows 的上屏实现（D3D11）；macOS / Linux 是 M6。

if(NOT WIN32)
    message(STATUS "playfast_session: no renderer for this platform yet, skipping")
    return()
endif()

find_package(SDL3 CONFIG REQUIRED)

# 着色器在构建时用 Windows SDK 的 fxc 编成字节码头文件，运行时不依赖 d3dcompiler。
find_program(FXC_EXECUTABLE fxc
    HINTS "$ENV{WindowsSdkVerBinPath}/x64" "$ENV{WindowsSdkVerBinPath}/x86"
    REQUIRED)

set(shader_source ${CMAKE_CURRENT_SOURCE_DIR}/shaders/nv12.hlsl)
set(shader_dir ${CMAKE_CURRENT_BINARY_DIR}/shaders)
file(MAKE_DIRECTORY ${shader_dir})

function(playfast_compile_shader output profile entry variable)
    add_custom_command(
        OUTPUT ${shader_dir}/${output}
        COMMAND ${FXC_EXECUTABLE} /nologo /O3 /T ${profile} /E ${entry} /Vn ${variable}
                /Fh ${shader_dir}/${output} ${shader_source}
        DEPENDS ${shader_source}
        COMMENT "Compiling shader ${output}"
        VERBATIM)
endfunction()

playfast_compile_shader(nv12_vs.h vs_4_0 vs_main g_nv12_vs)
playfast_compile_shader(nv12_ps.h ps_4_0 ps_main g_nv12_ps)
playfast_compile_shader(yuv444_ps.h ps_4_0 ps_yuv444 g_yuv444_ps)
playfast_compile_shader(ayuv_ps.h ps_4_0 ps_ayuv g_ayuv_ps)

add_library(playfast_session SHARED
    main.cpp
    d3d11_renderer.cpp
    d3d11_renderer.h
    ${shader_dir}/nv12_vs.h
    ${shader_dir}/nv12_ps.h
    ${shader_dir}/yuv444_ps.h
    ${shader_dir}/ayuv_ps.h
)
target_include_directories(playfast_session PRIVATE ${shader_dir})
target_link_libraries(playfast_session PRIVATE playfast::session_core playfast::client_common playfast::builtin_server SDL3::SDL3 d3d11 dxgi user32 gdi32 shell32 ole32 comctl32 crypt32)
if(MSVC AND PLAYFAST_BUILD_TESTS)
    # SDL3's imported target may be scoped to this directory. Only dynamically
    # linked builds expose individual capture/playback imports to the PE test.
    get_target_property(_pf_sdl_type SDL3::SDL3 TYPE)
    set_property(TARGET playfast_session PROPERTY PF_SDL_LINK_TYPE "${_pf_sdl_type}")
endif()
if(MSVC)
    target_link_libraries(playfast_session PRIVATE delayimp)
    target_link_options(playfast_session PRIVATE
        $<$<CONFIG:Debug>:/DELAYLOAD:libvpld.dll>
        $<$<NOT:$<CONFIG:Debug>>:/DELAYLOAD:libvpl.dll>
    )
endif()
target_compile_definitions(playfast_session PRIVATE PF_SESSION_BUILDING)
if(PLAYFAST_BUILD_MICROPHONE)
    target_compile_definitions(playfast_session PRIVATE PF_VOICE_CAPTURE=1)
    target_sources(playfast_session PRIVATE voice_capture.h)
endif()
set_target_properties(playfast_session PROPERTIES
    C_VISIBILITY_PRESET hidden
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN ON
)

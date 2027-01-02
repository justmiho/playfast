# playfast Windows 纯原生单文件安装器、卸载器与固实压缩打包器（零 Qt 依赖，完全符合 LGPLv3）。
#
# 构建产物：
#   - playfast_installer   : 纯 Win32 + Direct2D 安装器可执行文件壳（无任何第三方 DLL 依赖）
#   - playfast_uninstaller : 纯 Win32 + Direct2D 卸载程序（打包后释放为安装目录中的 uninstall.exe）
#   - playfast_packer      : 构建期固实 LZMS 压缩封装工具
#   - playfast-setup       : 一键收集客户端 + 卸载程序 + Qt/MSVC/vcpkg 动态库并封装为 dist/playfast-setup.exe

add_executable(playfast_installer WIN32
    main.cpp
    archive_format.h
    ui_common.h
    installer.rc
    installer.manifest
)
# 安装器自身静态链接 MSVC CRT（/MT），确保在未安装 VC++ 运行库的裸机 Windows 上也能直接双击运行
set_target_properties(playfast_installer PROPERTIES
    MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>"
)
target_compile_definitions(playfast_installer PRIVATE
    UNICODE
    _UNICODE
    PF_VERSION_STRING="${PROJECT_VERSION}"
)
target_link_libraries(playfast_installer PRIVATE
    user32
    gdi32
    shell32
    ole32
    oleaut32
    uuid
    dwmapi
    d2d1
    dwrite
    windowscodecs
    cabinet
    advapi32
    comctl32
)

add_executable(playfast_uninstaller WIN32
    uninstaller.cpp
    archive_format.h
    ui_common.h
    installer.rc
    installer.manifest
)
# 卸载器同样静态链接 MSVC CRT（/MT），不占用安装目录中的任何运行库 DLL，支持克隆至 %TEMP% 后完整自删除安装目录
set_target_properties(playfast_uninstaller PROPERTIES
    MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>"
)
target_compile_definitions(playfast_uninstaller PRIVATE
    UNICODE
    _UNICODE
    PF_VERSION_STRING="${PROJECT_VERSION}"
)
target_link_libraries(playfast_uninstaller PRIVATE
    user32
    gdi32
    shell32
    ole32
    oleaut32
    uuid
    dwmapi
    d2d1
    dwrite
    windowscodecs
    advapi32
    comctl32
)

add_executable(playfast_packer
    packer.cpp
    archive_format.h
)
target_compile_definitions(playfast_packer PRIVATE
    UNICODE
    _UNICODE
)
target_link_libraries(playfast_packer PRIVATE
    cabinet
)
if(MSVC)
    target_link_options(playfast_packer PRIVATE /ENTRY:wmainCRTStartup)
endif()

# 定位 windeployqt（用于自动收集 playfast_ui 所需的 Qt 6 LGPL 动态库与 QML 插件）
set(_pf_qt_bin_hints "")
if(TARGET Qt6::qmake)
    get_target_property(_pf_qmake_loc Qt6::qmake IMPORTED_LOCATION)
    if(_pf_qmake_loc)
        get_filename_component(_pf_qt_bin_dir "${_pf_qmake_loc}" DIRECTORY)
        list(APPEND _pf_qt_bin_hints "${_pf_qt_bin_dir}")
    endif()
endif()
find_program(PF_WINDEPLOYQT_EXECUTABLE
    NAMES windeployqt
    HINTS ${_pf_qt_bin_hints}
    PATH_SUFFIXES bin
)

# 收集 MSVC 运行时可再发行 DLL（msvcp140*.dll / vcruntime140*.dll / concrt140.dll）
set(CMAKE_INSTALL_SYSTEM_RUNTIME_LIBS_SKIP TRUE)
set(CMAKE_INSTALL_UCRT_LIBRARIES FALSE)
include(InstallRequiredSystemLibraries)

set(_pf_setup_output "${CMAKE_BINARY_DIR}/dist/playfast-setup.exe")
set(_pf_stage_dir "${CMAKE_BINARY_DIR}/installer_stage")
string(REPLACE ";" "|" _pf_msvc_runtime_pipe "${CMAKE_INSTALL_SYSTEM_RUNTIME_LIBS}")

set(_pf_setup_deps playfast playfast_installer playfast_uninstaller playfast_packer)
foreach(_role_target playfast_host playfast_session playfast_ui playfast_service playfast_service_worker)
    if(TARGET ${_role_target})
        list(APPEND _pf_setup_deps ${_role_target})
    endif()
endforeach()

add_custom_target(playfast-setup
    COMMAND "${CMAKE_COMMAND}"
        "-DBIN_DIR=$<TARGET_FILE_DIR:playfast>"
        "-DSTUB_EXE=$<TARGET_FILE:playfast_installer>"
        "-DUNINSTALLER_EXE=$<TARGET_FILE:playfast_uninstaller>"
        "-DPACKER_EXE=$<TARGET_FILE:playfast_packer>"
        "-DSTAGE_DIR=${_pf_stage_dir}"
        "-DOUTPUT_EXE=${_pf_setup_output}"
        "-DWINDEPLOYQT_EXE=${PF_WINDEPLOYQT_EXECUTABLE}"
        "-DQML_SOURCE_DIR=${CMAKE_SOURCE_DIR}/desktop/app"
        "-DSOURCE_ROOT=${CMAKE_SOURCE_DIR}"
        "-DBUILD_CONFIG=$<CONFIG>"
        "-DMSVC_RUNTIME_LIBS=${_pf_msvc_runtime_pipe}"
        "-DPROJECT_VERSION=${PROJECT_VERSION}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/stage_and_pack.cmake"
    DEPENDS ${_pf_setup_deps}
    COMMENT "Staging runtime files and packing single-file installer ${_pf_setup_output}"
    VERBATIM
)

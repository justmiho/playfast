# stage_and_pack.cmake：构建期自动收集 playfast 客户端、动态角色模块、vcpkg/MSVC/Qt 动态库，
# 并调用 playfast_packer 生成单个自解压安装程序 dist/playfast-setup.exe。

cmake_minimum_required(VERSION 3.25)

foreach(_req BIN_DIR STUB_EXE UNINSTALLER_EXE PACKER_EXE STAGE_DIR OUTPUT_EXE)
    if(NOT DEFINED ${_req} OR "${${_req}}" STREQUAL "")
        message(FATAL_ERROR "Missing required parameter: ${_req}")
    endif()
endforeach()

if(NOT EXISTS "${BIN_DIR}/playfast.exe")
    message(FATAL_ERROR "playfast.exe not found in ${BIN_DIR}")
endif()

message(STATUS "[playfast-setup] Preparing clean staging directory: ${STAGE_DIR}")
file(REMOVE_RECURSE "${STAGE_DIR}")
file(MAKE_DIRECTORY "${STAGE_DIR}")

# 1. 复制主启动器、卸载程序与所有客户端运行时 DLL（排除测试 DLL 与调试符号 .pdb）
file(COPY "${BIN_DIR}/playfast.exe" DESTINATION "${STAGE_DIR}")
configure_file("${UNINSTALLER_EXE}" "${STAGE_DIR}/uninstall.exe" COPYONLY)

file(GLOB _bin_dlls "${BIN_DIR}/*.dll")
foreach(_dll IN LISTS _bin_dlls)
    get_filename_component(_dll_name "${_dll}" NAME)
    if(_dll_name MATCHES "^test_" OR _dll_name MATCHES "_test\\.dll$")
        continue()
    endif()
    file(COPY "${_dll}" DESTINATION "${STAGE_DIR}")
endforeach()

# 2. 复制 MSVC C/C++ 运行时 DLL
if(DEFINED MSVC_RUNTIME_LIBS AND NOT "${MSVC_RUNTIME_LIBS}" STREQUAL "")
    string(REPLACE "|" ";" _crt_list "${MSVC_RUNTIME_LIBS}")
    foreach(_crt_dll IN LISTS _crt_list)
        if(EXISTS "${_crt_dll}")
            file(COPY "${_crt_dll}" DESTINATION "${STAGE_DIR}")
        endif()
    endforeach()
endif()

# 3. 若包含 Qt UI 模块，调用 windeployqt 部署 Qt 动态库与 QML 插件
if(EXISTS "${STAGE_DIR}/playfast_ui.dll")
    if(NOT DEFINED WINDEPLOYQT_EXE OR "${WINDEPLOYQT_EXE}" STREQUAL "" OR NOT EXISTS "${WINDEPLOYQT_EXE}")
        message(FATAL_ERROR "windeployqt not found; cannot deploy Qt runtime for playfast_ui.dll")
    endif()

    if("${BUILD_CONFIG}" STREQUAL "Debug")
        set(_qt_cfg_flag "--debug")
    else()
        set(_qt_cfg_flag "--release")
    endif()

    set(_windeploy_cmd
        "${WINDEPLOYQT_EXE}"
        ${_qt_cfg_flag}
        --no-translations
        --no-compiler-runtime
        --no-opengl-sw
        --no-system-d3d-compiler
        --no-system-dxc-compiler
    )
    if(DEFINED QML_SOURCE_DIR AND EXISTS "${QML_SOURCE_DIR}")
        list(APPEND _windeploy_cmd --qmldir "${QML_SOURCE_DIR}")
    endif()
    list(APPEND _windeploy_cmd "${STAGE_DIR}/playfast_ui.dll")

    message(STATUS "[playfast-setup] Running windeployqt on playfast_ui.dll ...")
    execute_process(
        COMMAND ${_windeploy_cmd}
        RESULT_VARIABLE _wd_rc
    )
    if(NOT _wd_rc EQUAL 0)
        message(FATAL_ERROR "windeployqt failed with exit code ${_wd_rc}")
    endif()

    # 移除仅开发期使用的 QML 调试器插件目录，减小安装包体积
    if(EXISTS "${STAGE_DIR}/qmltooling")
        file(REMOVE_RECURSE "${STAGE_DIR}/qmltooling")
    endif()
endif()

# 3.5. 随主包内置轻量 MiniSkydive 桥接、OS 抽象后端与外部拓展插件目录（与宿主管道协议版本严格同步，AI Core 数据包按需单独下载）
if(DEFINED SOURCE_ROOT AND EXISTS "${SOURCE_ROOT}/integrations/miniskydive/host_bridge.py")
    file(MAKE_DIRECTORY "${STAGE_DIR}/bridge")
    file(COPY "${SOURCE_ROOT}/integrations/miniskydive/host_bridge.py" DESTINATION "${STAGE_DIR}/bridge")
    foreach(_pf_bridge_pkg os_backend plugins)
        if(EXISTS "${SOURCE_ROOT}/integrations/miniskydive/${_pf_bridge_pkg}")
            file(COPY "${SOURCE_ROOT}/integrations/miniskydive/${_pf_bridge_pkg}"
                 DESTINATION "${STAGE_DIR}/bridge"
                 PATTERN "__pycache__" EXCLUDE
                 PATTERN "*.pyc" EXCLUDE)
        endif()
    endforeach()
endif()

# 4. 写入 LGPLv3 开源合规声明（安装后用户可在目录中直接查看，且所有 Qt 库均保持独立 DLL 可替换）
file(WRITE "${STAGE_DIR}/THIRD-PARTY-NOTICES.txt"
"playfast ${PROJECT_VERSION} - Third-Party Open Source Notices\r\n"
"============================================================\r\n\r\n"
"1. Qt Framework (LGPLv3)\r\n"
"   playfast dynamically links unmodified Qt 6 libraries (Qt6Core.dll, Qt6Gui.dll,\r\n"
"   Qt6Network.dll, Qt6Qml.dll, Qt6Quick.dll, Qt6QuickControls2.dll, and plugins)\r\n"
"   under the terms of the GNU Lesser General Public License version 3 (LGPLv3).\r\n"
"   Users may modify and replace the Qt dynamic libraries (.dll) in this installation\r\n"
"   directory with compatible versions in accordance with LGPLv3.\r\n"
"   Official Qt source code: https://download.qt.io/official_releases/qt/\r\n"
"   LGPLv3 License Text:     https://www.gnu.org/licenses/lgpl-3.0.txt\r\n\r\n"
"2. FFmpeg (LGPLv2.1+), SDL3 (zlib), OpenSSL (Apache-2.0), ngtcp2 (MIT),\r\n"
"   Intel oneVPL (MIT), Opus (BSD-3-Clause).\r\n"
)

# 5. 调用 playfast_packer 生成单文件自解压安装器
message(STATUS "[playfast-setup] Packing single-file installer -> ${OUTPUT_EXE}")
execute_process(
    COMMAND "${PACKER_EXE}"
        --stub "${STUB_EXE}"
        --input-dir "${STAGE_DIR}"
        --output "${OUTPUT_EXE}"
    RESULT_VARIABLE _pack_rc
)
if(NOT _pack_rc EQUAL 0)
    message(FATAL_ERROR "playfast_packer failed with exit code ${_pack_rc}")
endif()

message(STATUS "[playfast-setup] Single-file installer ready: ${OUTPUT_EXE}")

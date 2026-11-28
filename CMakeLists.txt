cmake_minimum_required(VERSION 3.21)

project(SusaToolbox VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

find_package(Qt6 6.5 REQUIRED COMPONENTS Widgets WebEngineWidgets WebChannel QuickWidgets Network)

qt_standard_project_setup()

qt_add_executable(SusaToolbox
    src/main.cpp
    src/shellwindow.h
    src/shellwindow.cpp
    src/toollist.h
    src/toollist.cpp
    src/toolprocess.h
    src/toolprocess.cpp
    res/app.rc
)

# 外壳网页全部打进 qrc：qrc:/web/index.html
qt_add_resources(SusaToolbox "shell_web"
    PREFIX "/web"
    BASE web
    FILES
        web/index.html
        web/style.css
        web/shell.js
        web/tool-default.png
        web/fault/fault-01.png
        web/fault/fault-02.png
        web/fault/fault-03.png
)

# 窗口/任务栏图标（exe 资源里的 ICO 给系统用，这张 PNG 给 Qt 用）
qt_add_resources(SusaToolbox "app_icon"
    PREFIX "/"
    FILES
        res/app.png
)

target_link_libraries(SusaToolbox PRIVATE
    Qt6::Widgets
    Qt6::WebEngineWidgets
    Qt6::WebChannel
    Qt6::QuickWidgets
    Qt6::Network
    dwmapi
    shell32     # 桌面快捷方式：SHGetKnownFolderPath / IShellLink
    ole32       # IShellLink / IPersistFile 走 COM
    uuid
)

set_target_properties(SusaToolbox PROPERTIES
    OUTPUT_NAME "SUSA Toolbox"
    WIN32_EXECUTABLE TRUE
    # exe 落在工程根目录，与 tools\ data\ 同层（plan §3 的安装布局）
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_SOURCE_DIR}"
    RUNTIME_OUTPUT_DIRECTORY_RELEASE "${CMAKE_SOURCE_DIR}"
    RUNTIME_OUTPUT_DIRECTORY_DEBUG "${CMAKE_SOURCE_DIR}"
)

# 调试用：-DSUSA_CONSOLE=ON 保留控制台，能看到 qDebug / WebEngine 报错
option(SUSA_CONSOLE "Keep console window for debugging" OFF)
if(SUSA_CONSOLE)
    set_target_properties(SusaToolbox PROPERTIES WIN32_EXECUTABLE FALSE)
endif()

if(MSVC)
    target_compile_options(SusaToolbox PRIVATE /utf-8 /W3)
endif()

# 终结化由 Qt 自动延迟执行，不再手动调 qt_finalize_executable

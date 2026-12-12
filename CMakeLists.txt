cmake_minimum_required(VERSION 3.21)

project(Kestrel VERSION 0.1.3 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# A launcher lives or dies by latency (AGENTS.md §5); an unspecified build type must never
# silently produce an unoptimized binary. Explicit -DCMAKE_BUILD_TYPE always wins.
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

# Link-time optimization for release builds when the compiler supports it.
if(CMAKE_BUILD_TYPE STREQUAL "Release")
    include(CheckIPOSupported)
    check_ipo_supported(RESULT ipo_supported OUTPUT ipo_output)
    if(ipo_supported)
        set(CMAKE_INTERPROCEDURAL_OPTIMIZATION_RELEASE ON)
    endif()
endif()

find_package(Qt6 6.6 REQUIRED COMPONENTS Core Gui Qml Quick QuickControls2 Concurrent DBus Test)

include(GNUInstallDirs)

qt_standard_project_setup()

qt_add_library(kestrel_core STATIC
    src/autostartmanager.cpp
    src/autostartmanager.h
    src/calculator.cpp
    src/calculator.h
    src/desktopentry.cpp
    src/desktopentry.h
    src/appindex.cpp
    src/appindex.h
    src/filesearchclient.cpp
    src/filesearchclient.h
    src/clipboardstore.cpp
    src/clipboardstore.h
    src/ranker.cpp
    src/ranker.h
    src/usagestore.cpp
    src/usagestore.h
    src/searchmodel.cpp
    src/searchmodel.h
    src/launcher.cpp
    src/launcher.h
    src/krunnerclient.cpp
    src/krunnerclient.h
    src/kglobalaccelclient.cpp
    src/kglobalaccelclient.h
)

target_include_directories(kestrel_core PUBLIC src)
target_link_libraries(kestrel_core PUBLIC Qt6::Core Qt6::Gui Qt6::Qml Qt6::Concurrent Qt6::DBus)

# QML files must live at the module root so `loadFromModule("Kestrel", "Main")` resolves.
# Aliases have to be set before qt_add_qml_module() reads the sources.
set_source_files_properties(qml/Main.qml PROPERTIES QT_RESOURCE_ALIAS Main.qml)
set_source_files_properties(qml/ResultDelegate.qml PROPERTIES QT_RESOURCE_ALIAS ResultDelegate.qml)
set_source_files_properties(qml/ShortcutHint.qml PROPERTIES QT_RESOURCE_ALIAS ShortcutHint.qml)
set_source_files_properties(qml/ActionPanel.qml PROPERTIES QT_RESOURCE_ALIAS ActionPanel.qml)
set_source_files_properties(qml/Toast.qml PROPERTIES QT_RESOURCE_ALIAS Toast.qml)
set_source_files_properties(qml/SettingsView.qml PROPERTIES QT_RESOURCE_ALIAS SettingsView.qml)

qt_add_qml_module(kestrel_core
    URI Kestrel
    VERSION 1.0
    RESOURCE_PREFIX /qt/qml
    QML_FILES
        qml/Main.qml
        qml/ResultDelegate.qml
        qml/ShortcutHint.qml
        qml/ActionPanel.qml
        qml/Toast.qml
        qml/SettingsView.qml
)

qt_add_executable(kestrel
    src/main.cpp
    src/iconimageprovider.cpp
    src/iconimageprovider.h
)

target_link_libraries(kestrel PRIVATE kestrel_core kestrel_coreplugin Qt6::Quick Qt6::QuickControls2
                                        Qt6::Gui)
qt_import_qml_plugins(kestrel)

install(TARGETS kestrel RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(FILES packaging/dev.kestrel.Kestrel.desktop
        DESTINATION ${CMAKE_INSTALL_DATADIR}/applications)
install(FILES packaging/dev.kestrel.Kestrel.svg
        DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/scalable/apps)

# Phase 1 Rust/CXX-Qt spike (docs/rust-migration/baseline.md §9). Opt-in: the
# production build stays pure C++ until the spike passes in a clean build dir.
option(KESTREL_ENABLE_RUST_SPIKE "Build the Rust/CXX-Qt/zbus Phase 1 spike" OFF)
if(KESTREL_ENABLE_RUST_SPIKE)
    find_package(CxxQt QUIET)
    if(NOT CxxQt_FOUND)
        include(FetchContent)
        FetchContent_Declare(
            CxxQt
            GIT_REPOSITORY https://github.com/kdab/cxx-qt-cmake.git
            GIT_TAG 0.10.0
            GIT_SHALLOW TRUE
        )
        FetchContent_MakeAvailable(CxxQt)
    endif()

    cxx_qt_import_crate(
        MANIFEST_PATH ${CMAKE_CURRENT_SOURCE_DIR}/rust/Cargo.toml
        CRATES kestrel_rust_spike
        LOCKED
        QT_MODULES Qt6::Core Qt6::Gui Qt6::Qml Qt6::Quick Qt6::QuickControls2
    )
    cxx_qt_import_qml_module(kestrel_rust_spike_qml
        URI "Kestrel.Spike"
        SOURCE_CRATE kestrel_rust_spike)

    qt_add_executable(tst_rust_spike rust/spike/main.cpp)
    target_link_libraries(tst_rust_spike PRIVATE kestrel_rust_spike_qml)
    qt_import_qml_plugins(tst_rust_spike)
endif()

enable_testing()

qt_add_executable(tst_core tests/tst_core.cpp)
target_link_libraries(tst_core PRIVATE kestrel_core Qt6::Test)
add_test(NAME tst_core COMMAND tst_core)

if(KESTREL_ENABLE_RUST_SPIKE)
    add_test(NAME rust_spike COMMAND tst_rust_spike)
    set_tests_properties(rust_spike PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
endif()

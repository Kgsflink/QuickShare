cmake_minimum_required(VERSION 3.16)
project(quickshare VERSION 2.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# ── Build options ───────────────────────────────────────────────
option(QS_BUILD_GUI     "Build with GUI support"          ON)
option(QS_ENABLE_GTK    "Enable GTK3 GUI (Linux)"         ON)
option(QS_ENABLE_TESTS  "Build unit tests"                OFF)

# ── Sources ─────────────────────────────────────────────────────
set(QS_SOURCES
    main.cpp
)

add_executable(quickshare ${QS_SOURCES})
target_include_directories(quickshare PRIVATE ${CMAKE_SOURCE_DIR})

# ── Platform-specific ───────────────────────────────────────────
if(WIN32)
    target_compile_definitions(quickshare PRIVATE QS_WINDOWS)
    target_link_libraries(quickshare PRIVATE ws2_32 Bcrypt Comdlg32 Shell32)
    # Subsystem: console for CLI, windows for pure GUI
    if(QS_BUILD_GUI)
        # Keep console for now (can switch to WIN32 subsystem for pure GUI)
        set_target_properties(quickshare PROPERTIES
            WIN32_EXECUTABLE FALSE)
    endif()
elseif(UNIX AND NOT APPLE)
    target_compile_definitions(quickshare PRIVATE QS_LINUX)
    target_link_libraries(quickshare PRIVATE pthread dl)

    # GTK3
    if(QS_BUILD_GUI AND QS_ENABLE_GTK)
        find_package(PkgConfig QUIET)
        if(PKG_CONFIG_FOUND)
            pkg_check_modules(GTK3 gtk+-3.0)
            if(GTK3_FOUND)
                target_compile_definitions(quickshare PRIVATE QS_HAS_GTK)
                target_include_directories(quickshare PRIVATE ${GTK3_INCLUDE_DIRS})
                target_link_libraries(quickshare PRIVATE ${GTK3_LIBRARIES})
                target_compile_options(quickshare PRIVATE ${GTK3_CFLAGS_OTHER})
                message(STATUS "GTK3 found — GUI enabled")
            else()
                message(STATUS "GTK3 not found — building CLI only")
                target_compile_definitions(quickshare PRIVATE QS_NO_GUI)
            endif()
        else()
            message(STATUS "pkg-config not found — building CLI only")
            target_compile_definitions(quickshare PRIVATE QS_NO_GUI)
        endif()
    endif()

    # Optional: libqrencode
    find_library(QRENCODE_LIB qrencode)
    if(QRENCODE_LIB)
        target_link_libraries(quickshare PRIVATE ${QRENCODE_LIB})
        message(STATUS "libqrencode found — QR codes enabled")
    else()
        message(STATUS "libqrencode not found — QR codes will use fallback")
    endif()
endif()

# ── Compiler flags ──────────────────────────────────────────────
if(MSVC)
    target_compile_options(quickshare PRIVATE /W3 /O2)
else()
    target_compile_options(quickshare PRIVATE
        -Wall -Wextra -Wno-unused-parameter
        -O2
    )
    # Strip on release
    if(CMAKE_BUILD_TYPE STREQUAL "Release")
        target_link_options(quickshare PRIVATE -s)
    endif()
endif()

# ── Install ─────────────────────────────────────────────────────
install(TARGETS quickshare
    RUNTIME DESTINATION bin
)
install(FILES metasploit/quickshare.rb
    DESTINATION share/metasploit-framework/modules/auxiliary/file_transfer
)

message(STATUS "")
message(STATUS "QuickShare v${PROJECT_VERSION} configuration:")
message(STATUS "  Platform : ${CMAKE_SYSTEM_NAME}")
message(STATUS "  GUI      : ${QS_BUILD_GUI}")
message(STATUS "  C++ Std  : ${CMAKE_CXX_STANDARD}")
message(STATUS "")

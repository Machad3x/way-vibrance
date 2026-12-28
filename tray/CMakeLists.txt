# SPDX-FileCopyrightText: 2026 machadex
#
# SPDX-License-Identifier: GPL-2.0-or-later

add_executable(wayvibrance-tray
    main.cpp
    resetbutton_p.h
    sliders_p.h
    switch_p.h
)

# common_limits.h lives at the repo root, not beside these sources.
target_include_directories(wayvibrance-tray PRIVATE ${CMAKE_SOURCE_DIR})

# Single source of truth for the version shown in the About / update dialogs.
target_compile_definitions(wayvibrance-tray PRIVATE WAVERBANCE_VERSION="${PROJECT_VERSION}")

target_link_libraries(wayvibrance-tray
    PRIVATE
        Qt6::Core
        Qt6::Gui
        Qt6::Network
        Qt6::Widgets
        Qt6::DBus
        KF6::CoreAddons
        KF6::DBusAddons
        KF6::GlobalAccel
        KF6::ConfigCore
)

# Interface translations, embedded in the binary. After changing any tr()
# text run `cmake --build build --target update_translations` and translate
# the new entries; i18n_test fails while a catalog is incomplete.
qt_add_translations(wayvibrance-tray
    TS_FILES
        translations/wayvibrance_pt_BR.ts
        translations/wayvibrance_zh_CN.ts
    RESOURCE_PREFIX /i18n
    LUPDATE_OPTIONS -locations none -no-obsolete
)

# Embedded as well, for runs without an installed icon.
qt_add_resources(wayvibrance-tray "icons" PREFIX / FILES icons/wayvibrance.svg)

install(TARGETS wayvibrance-tray DESTINATION ${KDE_INSTALL_BINDIR})

install(FILES org.kde.wayvibrance-tray.desktop DESTINATION ${KDE_INSTALL_APPDIR})

install(FILES icons/wayvibrance.svg DESTINATION ${KDE_INSTALL_ICONDIR}/hicolor/scalable/apps)

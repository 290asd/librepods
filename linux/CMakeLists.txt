cmake_minimum_required(VERSION 3.16)

project(linux VERSION 0.1 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD_REQUIRED ON)

if(WIN32)
    # Windows: no D-Bus/PulseAudio/OpenSSL. L2CAP goes through the LibrePods
    # bridge driver (../windows/driver), media control through WinRT/WASAPI.
    find_package(Qt6 REQUIRED COMPONENTS Quick Widgets Bluetooth Network LinguistTools)
    set(CMAKE_CXX_STANDARD 20)
    set(CMAKE_CXX_STANDARD_REQUIRED ON)
else()
    find_package(Qt6 REQUIRED COMPONENTS Quick Widgets Bluetooth DBus LinguistTools)
    find_package(OpenSSL REQUIRED)
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(PULSEAUDIO REQUIRED libpulse)
endif()

qt_standard_project_setup()

# Translation files
set(TS_FILES
    translations/librepods_tr.ts
)

set(LIBREPODS_COMMON_SOURCES
    main.cpp
    logger.h
    airpods_packets.h
    trayiconmanager.cpp
    trayiconmanager.h
    enums.h
    battery.hpp
    BasicControlCommand.hpp
    deviceinfo.hpp
    ble/bleutils.cpp
    ble/bleutils.h
    ble/blemanager.cpp
    ble/blemanager.h
    thirdparty/QR-Code-generator/qrcodegen.cpp
    thirdparty/QR-Code-generator/qrcodegen.hpp
    QRCodeImageProvider.hpp
    eardetection.hpp
)

if(WIN32)
    set(LIBREPODS_PLATFORM_SOURCES
        platform/win/winl2capsocket.cpp
        platform/win/winl2capsocket.h
        platform/win/winbluetooth.cpp
        platform/win/winbluetooth.h
        platform/win/BluetoothMonitor.cpp
        platform/win/BluetoothMonitor.h
        platform/win/mediacontroller.cpp
        platform/win/mediacontroller.h
        platform/win/systemsleepmonitor.hpp
        platform/win/autostartmanager.hpp
        ../windows/driver/lpl2cap_public.h
    )
else()
    set(LIBREPODS_PLATFORM_SOURCES
        media/mediacontroller.cpp
        media/mediacontroller.h
        media/pulseaudiocontroller.cpp
        media/pulseaudiocontroller.h
        media/playerstatuswatcher.cpp
        media/playerstatuswatcher.h
        BluetoothMonitor.cpp
        BluetoothMonitor.h
        autostartmanager.hpp
        systemsleepmonitor.hpp
    )
endif()

qt_add_executable(librepods
    ${LIBREPODS_COMMON_SOURCES}
    ${LIBREPODS_PLATFORM_SOURCES}
)

qt_add_qml_module(librepods
    URI linux
    VERSION 1.0
    QML_FILES
        Main.qml
        BatteryIndicator.qml
        SegmentedControl.qml
        PodColumn.qml
        Icon.qml
        KeysQRDialog.qml
)

# Add the resource file
qt_add_resources(librepods "resources"
    PREFIX "/icons"
    FILES
        assets/airpods.png
        assets/pod.png
        assets/pod_case.png
        assets/pod3.png
        assets/pod3_case.png
        assets/pod4_case.png
        assets/podpro.png
        assets/podpro_case.png
        assets/podmax.png
        assets/fonts/SF-Symbols-6.ttf
)

if(WIN32)
    target_link_libraries(librepods
        PRIVATE Qt6::Quick Qt6::Widgets Qt6::Bluetooth
                bthprops setupapi bcrypt ole32 powrprof windowsapp
    )
    target_include_directories(librepods PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    target_compile_definitions(librepods PRIVATE NOMINMAX UNICODE _UNICODE)
    set_target_properties(librepods PROPERTIES WIN32_EXECUTABLE ON)
    if(MSVC)
        target_compile_options(librepods PRIVATE /permissive- /Zc:__cplusplus /EHsc /utf-8)
    endif()
else()
    target_link_libraries(librepods
        PRIVATE Qt6::Quick Qt6::Widgets Qt6::Bluetooth Qt6::DBus OpenSSL::SSL OpenSSL::Crypto ${PULSEAUDIO_LIBRARIES}
    )
    target_include_directories(librepods PRIVATE ${PULSEAUDIO_INCLUDE_DIRS})
endif()

qt_add_executable(librepods-ctl
    librepods-ctl.cpp
)
target_link_libraries(librepods-ctl
    PRIVATE Qt6::Core Qt6::Network
)
install(TARGETS librepods-ctl
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)

include(GNUInstallDirs)
install(TARGETS librepods
    BUNDLE DESTINATION .
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)
if(NOT WIN32)
    install(FILES assets/me.kavishdevar.librepods.desktop
        DESTINATION "${CMAKE_INSTALL_DATAROOTDIR}/applications")
    install(FILES assets/librepods.svg
        DESTINATION "${CMAKE_INSTALL_DATAROOTDIR}/icons/hicolor/scalable/apps")
endif()

# Translation support
qt_add_translations(librepods
    TS_FILES ${TS_FILES}
    QM_FILES_OUTPUT_VARIABLE QM_FILES
)

# Install translation files
install(FILES ${QM_FILES}
    DESTINATION "${CMAKE_INSTALL_DATAROOTDIR}/librepods/translations")

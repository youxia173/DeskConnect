# SPDX-FileCopyrightText: (C) 2024 - 2026 Deskflow Developers
# SPDX-FileCopyrightText: (C) 2024 Symless Ltd
# SPDX-License-Identifier: MIT

set(target gui)

set(CMAKE_INCLUDE_CURRENT_DIR ON)

set(bluetooth_default OFF)
if(WIN32 OR CMAKE_SYSTEM_NAME STREQUAL "Linux")
  set(bluetooth_default ON)
endif()
option(ENABLE_BLUETOOTH "Build experimental PC Bluetooth direct transport" ${bluetooth_default})
if(ENABLE_BLUETOOTH)
  find_package(Qt6 ${REQUIRED_QT_VERSION} REQUIRED COMPONENTS Bluetooth)
endif()

find_package(Qt6 REQUIRED COMPONENTS Concurrent)
if(APPLE)
  set (platform_sources
    OSXHelpers.h
    OSXHelpers.mm
  )
endif()

add_library(${target} STATIC
  ${platform_sources}
  bluetooth/BluetoothFrame.h
  bluetooth/BluetoothTransport.cpp
  bluetooth/BluetoothTransport.h
  bluetooth/BluetoothSession.cpp
  bluetooth/BluetoothSession.h
  bluetooth/BluetoothDialog.cpp
  bluetooth/BluetoothDialog.h
  Autostart.cpp
  Autostart.h
  WindowsFirewall.cpp
  WindowsFirewall.h
  WindowsShellContextMenu.cpp
  WindowsShellContextMenu.h
  WifiInfo.cpp
  WifiInfo.h
  Diagnostic.cpp
  Diagnostic.h
  FileTail.cpp
  FileTail.h
  Logger.cpp
  Logger.h
  peer/PeerFiles.cpp
  peer/PeerFiles.h
  MultiConsole.cpp
  MainWindow.cpp
  MainWindow.h
  MainWindow.ui
  share/qr/qrcodegen.cpp
  share/qr/qrcodegen.hpp
  share/WebStream.cpp
  share/WebStream.h
  share/WebViewer.h
  share/WebShare.cpp
  share/WebShare.h
  share/WindowSource.cpp
  share/WindowSource.h
  share/SystemAudio.cpp
  share/SystemAudio.h
  share/ShareQuality.h
  share/ShareQuality.cpp
  share/VideoDatagrams.cpp
  share/VideoDatagrams.h
  share/VideoCodec.cpp
  share/VideoCodec.h
  share/ScreenPanel.h
  share/ScreenPanel.cpp
  share/ScreenView.h
  share/ScreenView.cpp
  share/ScreenInput.h
  share/ScreenInput.cpp
  share/ScreenLink.h
  share/ScreenLink.cpp
  capture/Capture.cpp
  capture/Capture.h
  capture/WindowTargets.cpp
  capture/WindowTargets.h
  capture/Canvas.cpp
  capture/Canvas.h
  capture/ToolIcons.h
  capture/Shortcuts.cpp
  capture/Shortcuts.h
  Messages.cpp
  Messages.h
  ScreenSetupModel.cpp
  ScreenSetupModel.h
  StyleUtils.h
  TlsUtility.cpp
  TlsUtility.h
  ReleaseInfo.cpp
  VersionChecker.cpp
  VersionChecker.h
  config/Screen.cpp
  config/Screen.h
  config/ScreenConfig.cpp
  config/ScreenConfig.h
  config/ScreenList.cpp
  config/ScreenList.h
  config/ServerConfig.cpp
  config/ServerConfig.h
  core/CoreProcess.cpp
  core/CoreProcess.h
  core/EthernetBeacon.cpp
  core/EthernetBeacon.h
  core/NetworkMonitor.cpp
  core/NetworkMonitor.h
  core/LinuxLoginSession.cpp
  core/LinuxLoginSession.h
  dialogs/AboutDialog.cpp
  dialogs/AboutDialog.h
  dialogs/AboutDialog.ui
  dialogs/ActionDialog.cpp
  dialogs/ActionDialog.h
  dialogs/ActionDialog.ui
  dialogs/ClientConfigDialog.h
  dialogs/ClientConfigDialog.cpp
  dialogs/ClientConfigDialog.ui
  dialogs/FingerprintDialog.cpp
  dialogs/FingerprintDialog.h
  dialogs/HelpDialog.cpp
  dialogs/HelpDialog.h
  dialogs/HotkeyDialog.cpp
  dialogs/HotkeyDialog.h
  dialogs/HotkeyDialog.ui
  dialogs/ScreenSettingsDialog.cpp
  dialogs/ScreenSettingsDialog.h
  dialogs/ScreenSettingsDialog.ui
  dialogs/ServerConfigDialog.cpp
  dialogs/ServerConfigDialog.h
  dialogs/ServerConfigDialog.ui
  dialogs/SettingsDialog.cpp
  dialogs/SettingsDialog.h
  dialogs/SettingsDialog.ui
  ipc/IpcClient.cpp
  ipc/IpcClient.h
  ipc/DaemonIpcClient.cpp
  ipc/DaemonIpcClient.h
  ipc/CoreIpcClient.cpp
  ipc/CoreIpcClient.h
  validators/AliasValidator.cpp
  validators/AliasValidator.h
  validators/ComputerNameValidator.cpp
  validators/ComputerNameValidator.h
  validators/EmptyStringValidator.cpp
  validators/EmptyStringValidator.h
  validators/IStringValidator.cpp
  validators/IStringValidator.h
  validators/LineEditValidator.cpp
  validators/LineEditValidator.h
  validators/ScreenDuplicationsValidator.cpp
  validators/ScreenDuplicationsValidator.h
  validators/ScreenNameValidator.cpp
  validators/ScreenNameValidator.h
  validators/SpacesValidator.cpp
  validators/SpacesValidator.h
  validators/ValidationError.cpp
  validators/ValidationError.h
  validators/IpAddressValidator.cpp
  validators/IpAddressValidator.h
  widgets/FingerprintPreview.cpp
  widgets/FingerprintPreview.h
  widgets/ClipboardProgressPopup.cpp
  widgets/ClipboardProgressPopup.h
  widgets/FileTransferProgressPanel.cpp
  widgets/FileTransferProgressPanel.h
  widgets/KeySequenceWidget.cpp
  widgets/KeySequenceWidget.h
  widgets/LogDock.cpp
  widgets/LogDock.h
  widgets/LogWidget.h
  widgets/LogWidget.cpp
  widgets/NewScreenWidget.cpp
  widgets/NewScreenWidget.h
  widgets/ScreenSetupView.cpp
  widgets/ScreenSetupView.h
  widgets/SearchWidget.h
  widgets/SearchWidget.cpp
  widgets/StatusBar.cpp
  widgets/StatusBar.h
  widgets/LatencyLabel.h
  widgets/TrashScreenWidget.cpp
  widgets/TrashScreenWidget.h
  widgets/SettingsDialogButtonBox.cpp
  widgets/SettingsDialogButtonBox.h
)

target_link_libraries(${target}
  PUBLIC
    common
    platform
    net
    Qt6::Widgets
  PRIVATE Qt6::Concurrent
)

set(DC_FFMPEG_ROOT "" CACHE PATH "FFmpeg shared SDK (Windows x64)")
if(WIN32 AND DC_FFMPEG_ROOT)
  target_include_directories(gui SYSTEM PRIVATE "${DC_FFMPEG_ROOT}/include")
  foreach(lib avcodec avutil swscale)
    target_link_libraries(gui PRIVATE "${DC_FFMPEG_ROOT}/lib/${lib}.lib")
  endforeach()
  foreach(lib avcodec avutil swscale swresample)
    file(GLOB runtime "${DC_FFMPEG_ROOT}/bin/${lib}-*.dll")
    if(NOT runtime)
      message(FATAL_ERROR "FFmpeg runtime missing: ${lib}")
    endif()
    foreach(dll IN LISTS runtime)
      add_custom_command(TARGET gui POST_BUILD COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:deskflow>"
                         COMMAND ${CMAKE_COMMAND} -E copy_if_different
                         "${dll}" "$<TARGET_FILE_DIR:deskflow>/" VERBATIM)
      install(FILES "${dll}" DESTINATION .)
    endforeach()
  endforeach()
  install(FILES "${DC_FFMPEG_ROOT}/LICENSE.txt" DESTINATION . RENAME FFmpeg-LICENSE.txt)
  target_compile_definitions(gui PRIVATE DC_AVCODEC)
elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  find_package(PkgConfig REQUIRED)
  pkg_check_modules(VIDEO_AV QUIET IMPORTED_TARGET libavcodec>=59 libavutil libswscale)
  if(VIDEO_AV_FOUND)
    target_link_libraries(gui PRIVATE PkgConfig::VIDEO_AV)
    target_compile_definitions(gui PRIVATE DC_AVCODEC)
  endif()
endif()

if(ENABLE_BLUETOOTH)
  target_link_libraries(${target} PUBLIC Qt6::Bluetooth)
  target_compile_definitions(${target} PRIVATE DESKCONNECT_BLUETOOTH)
endif()

if(WIN32)
  target_sources(${target} PRIVATE core/DirectEthernetAddress.cpp core/DirectEthernetAddress.h
                 share/DesktopDuplication.cpp share/DesktopDuplication.h)
  target_link_libraries(gui PRIVATE d3d11 dxgi)
  target_link_libraries(${target} PUBLIC wlanapi dwmapi shell32 iphlpapi ws2_32 ole32 user32 gdi32)
endif()

if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  target_link_libraries(gui PRIVATE Qt6::DBus)
  find_package(PkgConfig REQUIRED)
  pkg_check_modules(SHARE_PORTAL QUIET IMPORTED_TARGET libportal gstreamer-app-1.0 gstreamer-video-1.0 xkbcommon)
  if(SHARE_PORTAL_FOUND)
    target_sources(gui PRIVATE share/PortalScreen.cpp share/PortalScreen.h)
    target_compile_definitions(gui PRIVATE DC_SHARE_PORTAL)
    target_link_libraries(gui PRIVATE PkgConfig::SHARE_PORTAL)
  else()
    message(STATUS "Wayland screen sharing disabled: missing libportal/GStreamer development packages")
  endif()
endif()

if(BUILD_X11_SUPPORT AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
  find_package(PkgConfig REQUIRED)
  pkg_check_modules(CAPTURE_XCB REQUIRED IMPORTED_TARGET xcb)
  target_link_libraries(gui PRIVATE PkgConfig::CAPTURE_XCB Xtst X11)
  target_compile_definitions(gui PRIVATE DC_CAPTURE_X11)
  pkg_check_modules(WEB_XCOMPOSITE QUIET IMPORTED_TARGET xcb-composite)
  if(WEB_XCOMPOSITE_FOUND)
    target_link_libraries(gui PRIVATE PkgConfig::WEB_XCOMPOSITE)
    target_compile_definitions(gui PRIVATE DC_WEB_XCOMPOSITE)
  endif()
endif()

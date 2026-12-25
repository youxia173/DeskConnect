# SPDX-FileCopyrightText: (C) 2024 - 2025 Chris Rizzitello <sithlord48@gmail.com>
# SPDX-License-Identifier: MIT

# Brand-facing core binary name (GUI/daemon look this up via kCoreBinName).
set(CORE_BINARY "deskconnect-core")
if(WIN32)
  string(APPEND CORE_BINARY ".exe")
endif()

configure_file(Constants.h.in Constants.h @ONLY)
configure_file(VersionInfo.h.in VersionInfo.h @ONLY)

add_library(common STATIC
  GameMousePolicy.cpp
  GameMousePolicy.h
  InputLatency.h
  Action.cpp
  Action.h
  Coordinate.h
  Enums.h
  ExitCodes.h
  Hotkey.cpp
  Hotkey.h
  I18N.h
  I18N.cpp
  KeySequence.h
  KeySequence.cpp
  MouseLocatorBinding.h
  MouseLocatorBinding.cpp
  LogLevel.h
  NetworkProtocol.h
  PlatformInfo.h
  Settings.h
  Settings.cpp
  QSettingsProxy.cpp
  QSettingsProxy.h
  UrlConstants.h
  ${CMAKE_CURRENT_BINARY_DIR}/Constants.h
  ${CMAKE_CURRENT_BINARY_DIR}/VersionInfo.h
)

target_link_libraries(common PUBLIC Qt6::Core)
if(WIN32)
  target_link_libraries(common PRIVATE user32)
elseif(BUILD_X11_SUPPORT AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
  find_package(X11 QUIET)
  if(TARGET X11::Xfixes)
    target_compile_definitions(common PRIVATE DC_GAME_XFIXES)
    target_link_libraries(common PRIVATE X11::Xfixes X11::X11)
  endif()
endif()

target_include_directories(common
  PUBLIC
    $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/src/lib>
    $<BUILD_INTERFACE:${CMAKE_BINARY_DIR}/src/lib>
)

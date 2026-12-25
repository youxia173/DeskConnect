# SPDX-FileCopyrightText: (C) 2025 Deskflow Developers
# SPDX-License-Identifier: MIT

create_test(
  NAME BluetoothTests
  DEPENDS gui
  SOURCE BluetoothTests.cpp
  WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/src/lib/gui"
)
set_tests_properties(BluetoothTests PROPERTIES TIMEOUT 60)

create_test(
  NAME PinZoomTests
  DEPENDS gui
  SOURCE PinZoomTests.cpp
  WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/src/lib/gui"
)
set_tests_properties(PinZoomTests PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

create_test(
  NAME LinuxLoginSessionTests
  DEPENDS gui
  SOURCE LinuxLoginSessionTests.cpp
  WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/src/lib/gui"
)

create_test(
  NAME NetworkMonitorTests
  DEPENDS gui
  SOURCE NetworkMonitorTests.cpp
  WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/src/lib/gui"
)

create_test(
  NAME ScreenShareTests
  DEPENDS gui
  SOURCE ScreenShareTests.cpp
  WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/src/lib/gui"
)
set_tests_properties(ScreenShareTests PROPERTIES TIMEOUT 60)
if(TARGET web-rtc)
  add_dependencies(ScreenShareTests web-rtc)
endif()

create_test(
  NAME PeerFilesTests
  DEPENDS gui
  SOURCE PeerFilesTests.cpp
  WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/src/lib/gui"
)
set_tests_properties(PeerFilesTests PROPERTIES TIMEOUT 90)

create_test(
  NAME VersionCheckerTests
  DEPENDS gui
  SOURCE VersionCheckerTests.cpp
  WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/src/lib/gui"
)

create_test(
  NAME CoreLifecycleTests
  DEPENDS gui
  SOURCE CoreLifecycleTests.cpp
  WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/src/lib/gui"
)

create_test(
  NAME ClipboardProgressTests
  DEPENDS gui
  SOURCE ClipboardProgressTests.cpp
  WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/src/lib/gui"
)
set_tests_properties(ClipboardProgressTests PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

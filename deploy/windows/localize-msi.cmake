# SPDX-License-Identifier: MIT
if(NOT CPACK_GENERATOR STREQUAL "WIX")
  return()
endif()
find_program(DC_POWERSHELL NAMES pwsh powershell REQUIRED)
foreach(package IN LISTS CPACK_PACKAGE_FILES)
  if(package MATCHES "[.]msi$")
    execute_process(
      COMMAND "${DC_POWERSHELL}" -NoProfile -NonInteractive -File
              "${CMAKE_CURRENT_LIST_DIR}/localize-msi.ps1" -Package "${package}"
              -Architecture "${CPACK_WIX_ARCHITECTURE}"
      COMMAND_ERROR_IS_FATAL ANY
    )
  endif()
endforeach()

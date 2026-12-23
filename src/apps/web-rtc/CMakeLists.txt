# SPDX-License-Identifier: MIT
find_program(DC_GO go)
if(NOT DC_GO)
  message(STATUS "Go not found: web viewer uses JPEG/PCM only")
  return()
endif()
execute_process(COMMAND "${DC_GO}" version OUTPUT_VARIABLE go_version)
if(NOT go_version MATCHES "go1\\.([0-9]+)" OR CMAKE_MATCH_1 LESS 25)
  message(STATUS "WebRTC requires Go >= 1.25: using JPEG/PCM only")
  return()
endif()
set(out "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}")
if(CMAKE_CONFIGURATION_TYPES)
  string(APPEND out "/$<CONFIG>")
endif()
set(helper "${out}/deskconnect-rtc${CMAKE_EXECUTABLE_SUFFIX}")
add_custom_command(OUTPUT "${helper}"
  COMMAND ${CMAKE_COMMAND} -E make_directory "${out}"
  COMMAND ${CMAKE_COMMAND} -E env CGO_ENABLED=0 "${DC_GO}" build -mod=readonly -trimpath
          "-ldflags=-s -w" -o "${helper}" .
  WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
  DEPENDS main.go go.mod go.sum VERBATIM)
add_custom_target(web-rtc ALL DEPENDS "${helper}")
add_dependencies(deskflow web-rtc)
install(PROGRAMS "${helper}" DESTINATION "${CMAKE_INSTALL_BINDIR}")
install(FILES deskconnect-rtc-NOTICES.txt DESTINATION "${CMAKE_INSTALL_BINDIR}")

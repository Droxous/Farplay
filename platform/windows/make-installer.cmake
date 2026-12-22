# SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#
# Makes the Windows installer out of a folder with the finished app:
#   cmake -DSOURCE=dist/Farplay -DOUTPUT=dist/Farplay-setup.exe -P platform/windows/make-installer.cmake
# Needs NSIS (https://nsis.sourceforge.io) 3 or newer, on any system it runs on.

cmake_minimum_required(VERSION 3.20)
if(NOT SOURCE OR NOT OUTPUT)
	message(FATAL_ERROR "SOURCE (the folder with the app) and OUTPUT (the installer to write) are needed")
endif()
get_filename_component(SOURCE "${SOURCE}" ABSOLUTE BASE_DIR "${CMAKE_CURRENT_BINARY_DIR}")
get_filename_component(OUTPUT "${OUTPUT}" ABSOLUTE BASE_DIR "${CMAKE_CURRENT_BINARY_DIR}")
if(NOT OUTPUT MATCHES "\\.exe$")
	message(FATAL_ERROR "OUTPUT has to end with .exe, but is ${OUTPUT}")
endif()
if(NOT EXISTS "${SOURCE}/Farplay.exe")
	message(FATAL_ERROR "${SOURCE} holds no Farplay.exe")
endif()
find_program(MAKENSIS makensis HINTS "$ENV{ProgramFiles\(x86\)}/NSIS" "$ENV{ProgramFiles}/NSIS" REQUIRED)

file(READ "${CMAKE_CURRENT_LIST_DIR}/../../CMakeLists.txt" project)
if(NOT project MATCHES "project\\([^)]*VERSION ([0-9]+\\.[0-9]+\\.[0-9]+)")
	message(FATAL_ERROR "The version wasn't found in CMakeLists.txt")
endif()
set(VERSION "${CMAKE_MATCH_1}")

# The uninstaller removes these files by name, then the folders that are empty after that
set(remove "")
file(GLOB_RECURSE files LIST_DIRECTORIES false RELATIVE "${SOURCE}" "${SOURCE}/*")
foreach(name IN LISTS files)
	string(REPLACE "/" "\\" name "${name}")
	string(APPEND remove "Delete \"$INSTDIR\\${name}\"\n")
endforeach()
file(GLOB_RECURSE entries LIST_DIRECTORIES true RELATIVE "${SOURCE}" "${SOURCE}/*")
set(folders "")
foreach(name IN LISTS entries)
	if(IS_DIRECTORY "${SOURCE}/${name}")
		list(APPEND folders "${name}")
	endif()
endforeach()
# The longer names first, so a folder comes after the ones inside it
list(SORT folders ORDER DESCENDING)
foreach(name IN LISTS folders)
	string(REPLACE "/" "\\" name "${name}")
	string(APPEND remove "RMDir \"$INSTDIR\\${name}\"\n")
endforeach()
set(REMOVE "${OUTPUT}.remove.nsh")
file(WRITE "${REMOVE}" "${remove}")

# On Windows NSIS finds nothing behind a path with forward slashes
if(CMAKE_HOST_WIN32)
	foreach(path SOURCE REMOVE OUTPUT)
		string(REPLACE "/" "\\" ${path} "${${path}}")
	endforeach()
endif()
execute_process(
	COMMAND "${MAKENSIS}" -V2 "-DVERSION=${VERSION}" "-DSOURCE=${SOURCE}" "-DREMOVE=${REMOVE}" "-DOUTPUT=${OUTPUT}" installer.nsi
	WORKING_DIRECTORY "${CMAKE_CURRENT_LIST_DIR}"
	RESULT_VARIABLE result)
file(REMOVE "${REMOVE}")
if(NOT result EQUAL 0)
	message(FATAL_ERROR "Making the installer failed")
endif()
message(STATUS "Farplay ${VERSION}: ${OUTPUT}")

cmake_minimum_required(VERSION 3.24)

# The oldest systems the app runs on (has to be known before the compilers are set up)
if(CMAKE_HOST_APPLE AND NOT CMAKE_OSX_DEPLOYMENT_TARGET)
	if(CMAKE_SYSTEM_NAME STREQUAL "iOS")
		set(CMAKE_OSX_DEPLOYMENT_TARGET "15.0" CACHE STRING "Oldest iOS version the app runs on")
	elseif(NOT CMAKE_SYSTEM_NAME OR CMAKE_SYSTEM_NAME STREQUAL "Darwin")
		set(CMAKE_OSX_DEPLOYMENT_TARGET "12.0" CACHE STRING "Oldest macOS version the app runs on")
	endif()
endif()

project(Farplay VERSION 0.2.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
	set(CMAKE_BUILD_TYPE RelWithDebInfo)
endif()

option(FARPLAY_BUILD_TESTS "Build the unit tests" ON)
option(FARPLAY_FETCH_SDL "Download and build SDL3 instead of using an installed copy" ON)

list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")
include(FetchContent)

if(VCPKG_TOOLCHAIN AND NOT PKG_CONFIG_EXECUTABLE)
	# Use the pkgconf vcpkg built for this machine: it only looks at vcpkg's libraries,
	# which is what cross builds (and Windows, which has no pkg-config) need
	find_program(PKG_CONFIG_EXECUTABLE NAMES pkgconf
		PATHS "${VCPKG_INSTALLED_DIR}/${VCPKG_HOST_TRIPLET}/tools/pkgconf"
		NO_DEFAULT_PATH NO_CMAKE_FIND_ROOT_PATH)
endif()
set(FETCHCONTENT_QUIET OFF)

if(MSVC)
	# A crash report from a release build says where in the app it happened as a number;
	# the symbol file made next to the app (and not shipped with it) turns that into a line
	add_compile_options(/Z7)
	add_link_options(/DEBUG /OPT:REF /OPT:ICF)
endif()

if(MSVC AND CMAKE_CXX_COMPILER_ID MATCHES "Clang")
	# Visual Studio's C++ library refuses clang-cl versions older than the one it ships with
	include(CheckCXXSourceCompiles)
	check_cxx_source_compiles("#include <string>\nint main() { return 0; }" FARPLAY_STL_ACCEPTS_COMPILER)
	if(NOT FARPLAY_STL_ACCEPTS_COMPILER)
		message(WARNING "This clang-cl (${CMAKE_CXX_COMPILER_VERSION}) is older than Visual Studio's C++ library expects. "
			"Building anyway; use the clang-cl that comes with Visual Studio if this fails.")
		add_compile_definitions(_ALLOW_COMPILER_AND_STL_VERSION_MISMATCH)
	endif()
endif()

# ---------------------------------------------------------------------------
# Streaming core: the chiaki-ng protocol library (AGPL-3.0), built as-is
# ---------------------------------------------------------------------------
set(CHIAKI_ENABLE_TESTS OFF CACHE BOOL "" FORCE)
set(CHIAKI_ENABLE_CLI OFF CACHE BOOL "" FORCE)
set(CHIAKI_ENABLE_GUI OFF CACHE BOOL "" FORCE)
set(CHIAKI_ENABLE_ANDROID OFF CACHE BOOL "" FORCE)
set(CHIAKI_ENABLE_BOREALIS OFF CACHE BOOL "" FORCE)
set(CHIAKI_ENABLE_SETSU OFF CACHE STRING "" FORCE)
set(CHIAKI_ENABLE_STEAMDECK_NATIVE OFF CACHE STRING "" FORCE)
set(CHIAKI_ENABLE_STEAM_SHORTCUT OFF CACHE BOOL "" FORCE)
set(CHIAKI_ENABLE_SPEEX OFF CACHE STRING "" FORCE)
set(CHIAKI_ENABLE_FFMPEG_DECODER OFF CACHE STRING "" FORCE)
set(CHIAKI_ENABLE_PI_DECODER OFF CACHE STRING "" FORCE)
set(CHIAKI_USE_SYSTEM_JERASURE OFF CACHE STRING "" FORCE)
set(CHIAKI_USE_SYSTEM_NANOPB OFF CACHE STRING "" FORCE)
set(CHIAKI_USE_SYSTEM_CURL OFF CACHE STRING "" FORCE)
# curl is only used for a few HTTPS and WebSocket requests. Leaving out its optional
# extras keeps whatever else is installed on the build machine (Homebrew, for one,
# with headers of another OpenSSL) out of the build and out of the app.
set(USE_NGHTTP2 OFF CACHE BOOL "" FORCE)
set(USE_LIBIDN2 OFF CACHE BOOL "" FORCE)
set(CURL_USE_LIBPSL OFF CACHE BOOL "" FORCE)
set(CURL_USE_LIBSSH2 OFF CACHE BOOL "" FORCE)
set(CURL_BROTLI OFF CACHE BOOL "" FORCE)
set(CURL_ZSTD OFF CACHE BOOL "" FORCE)
if(NOT WIN32)
	# Where curl has no CA bundle path compiled in (phones), OpenSSL's defaults apply,
	# which the app points at its own bundle through SSL_CERT_FILE
	set(CURL_CA_FALLBACK ON CACHE BOOL "" FORCE)
endif()
set(FARPLAY_OSX_DEPLOYMENT_TARGET "${CMAKE_OSX_DEPLOYMENT_TARGET}")
add_subdirectory(third_party/chiaki-ng EXCLUDE_FROM_ALL)
if(APPLE)
	# chiaki-ng's build file replaces the deployment target with the build machine's own
	# OS version, which suits the way its app is packaged but would keep this one from
	# running on anything older than the machine it was built on
	set(CMAKE_OSX_DEPLOYMENT_TARGET "${FARPLAY_OSX_DEPLOYMENT_TARGET}" CACHE STRING "Oldest OS version the app runs on" FORCE)
endif()
if(MSVC AND TARGET gf_complete)
	# gf_cpu.c calls __cpuidex without including the header that declares it
	target_compile_options(gf_complete PRIVATE /FIintrin.h)
endif()

# ---------------------------------------------------------------------------
# SDL3: window, input, gamepads, audio and rendering on every platform
# ---------------------------------------------------------------------------
if(FARPLAY_FETCH_SDL)
	if(ANDROID)
		# The Java side of SDL loads libSDL3.so by name
		set(SDL_SHARED ON CACHE BOOL "" FORCE)
		set(SDL_STATIC OFF CACHE BOOL "" FORCE)
	else()
		set(SDL_SHARED OFF CACHE BOOL "" FORCE)
		set(SDL_STATIC ON CACHE BOOL "" FORCE)
	endif()
	if(APPLE)
		# Controllers are reached through the system's own HID support there
		set(SDL_HIDAPI_LIBUSB OFF CACHE BOOL "" FORCE)
	endif()
	set(SDL_TEST_LIBRARY OFF CACHE BOOL "" FORCE)
	set(SDL_TESTS OFF CACHE BOOL "" FORCE)
	set(SDL_EXAMPLES OFF CACHE BOOL "" FORCE)
	set(SDL_INSTALL OFF CACHE BOOL "" FORCE)
	FetchContent_Declare(SDL3
		GIT_REPOSITORY https://github.com/libsdl-org/SDL.git
		GIT_TAG release-3.4.22
		GIT_SHALLOW TRUE
		EXCLUDE_FROM_ALL)
	FetchContent_MakeAvailable(SDL3)
else()
	find_package(SDL3 REQUIRED CONFIG)
endif()

# ---------------------------------------------------------------------------
# Dear ImGui: the user interface
# ---------------------------------------------------------------------------
FetchContent_Declare(imgui
	GIT_REPOSITORY https://github.com/ocornut/imgui.git
	GIT_TAG v1.93.1
	GIT_SHALLOW TRUE)
FetchContent_MakeAvailable(imgui)

add_library(imgui STATIC
	${imgui_SOURCE_DIR}/imgui.cpp
	${imgui_SOURCE_DIR}/imgui_draw.cpp
	${imgui_SOURCE_DIR}/imgui_tables.cpp
	${imgui_SOURCE_DIR}/imgui_widgets.cpp
	${imgui_SOURCE_DIR}/backends/imgui_impl_sdl3.cpp
	${imgui_SOURCE_DIR}/backends/imgui_impl_sdlrenderer3.cpp)
target_include_directories(imgui PUBLIC ${imgui_SOURCE_DIR} ${imgui_SOURCE_DIR}/backends)
target_link_libraries(imgui PUBLIC SDL3::SDL3)

# ---------------------------------------------------------------------------
# RNNoise: takes fans and keyboards out of what the microphone picks up
# ---------------------------------------------------------------------------
# It has no build file for CMake; the sources are all there is to it
FetchContent_Declare(rnnoise
	GIT_REPOSITORY https://github.com/xiph/rnnoise.git
	GIT_TAG 6cbfd53eb348a8d394e0757b4025c6ded34eb2b6) # v0.1.1
FetchContent_MakeAvailable(rnnoise)
add_library(rnnoise STATIC
	${rnnoise_SOURCE_DIR}/src/celt_lpc.c
	${rnnoise_SOURCE_DIR}/src/denoise.c
	${rnnoise_SOURCE_DIR}/src/kiss_fft.c
	${rnnoise_SOURCE_DIR}/src/pitch.c
	${rnnoise_SOURCE_DIR}/src/rnn.c
	${rnnoise_SOURCE_DIR}/src/rnn_data.c
	${rnnoise_SOURCE_DIR}/src/rnn_reader.c)
target_include_directories(rnnoise SYSTEM PUBLIC ${rnnoise_SOURCE_DIR}/include)
# Two of its names are so general that another library may have them as well
target_compile_definitions(rnnoise PRIVATE common=rnnoise_common_state compute_rnn=rnnoise_compute_rnn)
if(MSVC)
	target_compile_definitions(rnnoise PRIVATE _USE_MATH_DEFINES _CRT_SECURE_NO_WARNINGS)
	target_compile_options(rnnoise PRIVATE /W0)
else()
	target_compile_options(rnnoise PRIVATE -w)
	target_link_libraries(rnnoise PUBLIC m)
endif()

# ---------------------------------------------------------------------------
# JSON for settings
# ---------------------------------------------------------------------------
find_package(nlohmann_json CONFIG QUIET)
if(NOT nlohmann_json_FOUND)
	FetchContent_Declare(nlohmann_json
		URL https://github.com/nlohmann/json/releases/download/v3.11.3/json.tar.xz
		URL_HASH SHA256=d6c65aca6b1ed68e7a182f4757257b107ae403032760ed6ef121c9d55e81757d)
	FetchContent_MakeAvailable(nlohmann_json)
endif()

# ---------------------------------------------------------------------------
# FFmpeg: video decoding (hardware accelerated where the platform offers it)
# ---------------------------------------------------------------------------
add_library(farplay_ffmpeg INTERFACE)
if(NOT VCPKG_TOOLCHAIN)
	find_package(PkgConfig QUIET)
	if(PkgConfig_FOUND)
		pkg_check_modules(FFMPEG_PC IMPORTED_TARGET libavcodec libavutil libswscale)
	endif()
endif()
if(FFMPEG_PC_FOUND)
	target_link_libraries(farplay_ffmpeg INTERFACE PkgConfig::FFMPEG_PC)
else()
	# vcpkg ships a find module for FFmpeg that also knows the system libraries it needs
	find_package(FFMPEG REQUIRED)
	target_include_directories(farplay_ffmpeg INTERFACE ${FFMPEG_INCLUDE_DIRS})
	target_link_directories(farplay_ffmpeg INTERFACE ${FFMPEG_LIBRARY_DIRS})
	target_link_libraries(farplay_ffmpeg INTERFACE ${FFMPEG_LIBRARIES})
endif()
if(APPLE)
	# What a static FFmpeg with VideoToolbox needs from the system
	target_link_libraries(farplay_ffmpeg INTERFACE
		"-framework VideoToolbox" "-framework CoreMedia" "-framework CoreVideo"
		"-framework CoreFoundation" "-framework Security")
endif()

# ---------------------------------------------------------------------------
# Embedded assets
# ---------------------------------------------------------------------------
function(farplay_embed out_var symbol input)
	set(output "${CMAKE_CURRENT_BINARY_DIR}/embedded/${symbol}.c")
	add_custom_command(OUTPUT "${output}"
		COMMAND ${CMAKE_COMMAND} -DINPUT=${input} -DOUTPUT=${output} -DSYMBOL=${symbol}
			-P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/EmbedFile.cmake"
		MAIN_DEPENDENCY "${input}"
		DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/cmake/EmbedFile.cmake")
	set(${out_var} ${${out_var}} "${output}" PARENT_SCOPE)
endfunction()

set(EMBEDDED_SOURCES)
farplay_embed(EMBEDDED_SOURCES font_inter_regular "${CMAKE_CURRENT_SOURCE_DIR}/assets/fonts/Inter-Regular.otf")
farplay_embed(EMBEDDED_SOURCES font_inter_semibold "${CMAKE_CURRENT_SOURCE_DIR}/assets/fonts/Inter-SemiBold.otf")
farplay_embed(EMBEDDED_SOURCES icon_png "${CMAKE_CURRENT_SOURCE_DIR}/assets/icon/farplay-256.png")

# Every package carries the licences of what it is made of, inside the app
set(licences_text "")
foreach(file THIRD_PARTY_NOTICES.md LICENSE licenses/LGPL-2.1.txt licenses/Apache-2.0.txt assets/fonts/LICENSE.txt)
	file(READ "${CMAKE_CURRENT_SOURCE_DIR}/${file}" text)
	string(APPEND licences_text "==== ${file} ====\n\n${text}\n\n")
	set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/${file}")
endforeach()
file(CONFIGURE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/licences.txt" CONTENT "@licences_text@" @ONLY)
farplay_embed(EMBEDDED_SOURCES licences_txt "${CMAKE_CURRENT_BINARY_DIR}/licences.txt")

# Phones have no certificate file OpenSSL could read, so the app carries Mozilla's list
if(ANDROID OR CMAKE_SYSTEM_NAME STREQUAL "iOS")
	set(FARPLAY_EMBED_CA_BUNDLE_DEFAULT ON)
else()
	set(FARPLAY_EMBED_CA_BUNDLE_DEFAULT OFF)
endif()
option(FARPLAY_EMBED_CA_BUNDLE "Carry a CA certificate bundle inside the app" ${FARPLAY_EMBED_CA_BUNDLE_DEFAULT})
if(FARPLAY_EMBED_CA_BUNDLE)
	farplay_embed(EMBEDDED_SOURCES ca_bundle_pem "${CMAKE_CURRENT_SOURCE_DIR}/assets/cacert.pem")
endif()

# ---------------------------------------------------------------------------
# The app, as a static library (shared by the executable and the tests)
# ---------------------------------------------------------------------------
add_library(farplay_core STATIC
	src/version.cpp
	src/crash.cpp
	src/updates.cpp
	src/log.cpp
	src/main_queue.cpp
	src/util.cpp
	src/settings.cpp
	src/discovery.cpp
	src/registration.cpp
	src/http.cpp
	src/psn.cpp
	src/video_decoder.cpp
	src/video_renderer.cpp
	src/sharpen.cpp
	src/enhance.cpp
	src/glow.cpp
	src/input_assist.cpp
	src/mkv_writer.cpp
	src/recorder.cpp
	src/shortcuts.cpp
	src/screenshot.cpp
	src/audio.cpp
	src/noise_reducer.cpp
	src/night_sound.cpp
	src/pacing.cpp
	src/link_probe.cpp
	src/direct_video.cpp
	src/direct_video_android.cpp
	src/direct_video_linux.cpp
	src/report_files.cpp
	src/stream_history.cpp
	src/stream_report.cpp
	src/stream_tuning.cpp
	src/gamepads.cpp
	src/input_thread.cpp
	src/keyboard.cpp
	src/touch_controls.cpp
	src/stream_session.cpp
	src/ui_theme.cpp
	src/ui_draw.cpp
	src/ui_widgets.cpp
	src/ui_home.cpp
	src/ui_history.cpp
	src/ui_dialogs.cpp
	src/ui_settings.cpp
	src/ui_stream.cpp
	src/ui_touch_editor.cpp
	src/app.cpp
	${EMBEDDED_SOURCES})
target_include_directories(farplay_core PUBLIC src)
# Which build this is, for reports: the source revision, where the build service says so
set(FARPLAY_BUILD "local")
if(DEFINED ENV{GITHUB_SHA})
	string(SUBSTRING "$ENV{GITHUB_SHA}" 0 8 FARPLAY_BUILD)
endif()
set_source_files_properties(src/version.cpp PROPERTIES
	COMPILE_DEFINITIONS "FARPLAY_VERSION=\"${PROJECT_VERSION}\";FARPLAY_BUILD=\"${FARPLAY_BUILD}\"")
if(FARPLAY_EMBED_CA_BUNDLE)
	target_compile_definitions(farplay_core PRIVATE FARPLAY_EMBED_CA_BUNDLE=1)
endif()
target_link_libraries(farplay_core PUBLIC
	chiaki-lib
	SDL3::SDL3
	imgui
	farplay_ffmpeg
	nlohmann_json::nlohmann_json
	CURL::libcurl
	rnnoise
	${CMAKE_DL_LIBS})
if(WIN32)
	# Desktop shortcuts are made through the shell's COM interfaces
	target_link_libraries(farplay_core PUBLIC ole32 uuid shell32)
endif()
if(MSVC)
	# Also true for clang-cl, which takes the same options
	target_compile_definitions(farplay_core PUBLIC NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
	target_compile_options(farplay_core PRIVATE /utf-8 /W3)
else()
	target_compile_options(farplay_core PRIVATE -Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers)
endif()

# ---------------------------------------------------------------------------
# Executable / app bundle / Android shared library
# ---------------------------------------------------------------------------
if(ANDROID)
	add_library(farplay SHARED src/main.cpp)
	set_target_properties(farplay PROPERTIES OUTPUT_NAME main)
	target_link_libraries(farplay PRIVATE farplay_core android log mediandk nativewindow EGL GLESv2)
elseif(APPLE)
	set(FARPLAY_BUNDLE_ID "io.github.farplay" CACHE STRING "Bundle identifier")
	add_executable(farplay MACOSX_BUNDLE src/main.cpp)
	if(CMAKE_SYSTEM_NAME STREQUAL "iOS")
		set(FARPLAY_PLIST "${CMAKE_CURRENT_SOURCE_DIR}/platform/ios/Info.plist.in")
		target_sources(farplay PRIVATE platform/ios/LaunchScreen.storyboard platform/ios/Assets.xcassets)
		set_source_files_properties(platform/ios/LaunchScreen.storyboard platform/ios/Assets.xcassets
			PROPERTIES MACOSX_PACKAGE_LOCATION Resources)
		set_target_properties(farplay PROPERTIES XCODE_ATTRIBUTE_ASSETCATALOG_COMPILER_APPICON_NAME "AppIcon")
	else()
		set(FARPLAY_PLIST "${CMAKE_CURRENT_SOURCE_DIR}/platform/macos/Info.plist.in")
		target_sources(farplay PRIVATE platform/macos/Farplay.icns)
		set_source_files_properties(platform/macos/Farplay.icns PROPERTIES MACOSX_PACKAGE_LOCATION Resources)
	endif()
	set_target_properties(farplay PROPERTIES
		OUTPUT_NAME Farplay
		MACOSX_BUNDLE_INFO_PLIST "${FARPLAY_PLIST}"
		MACOSX_BUNDLE_GUI_IDENTIFIER "${FARPLAY_BUNDLE_ID}"
		MACOSX_BUNDLE_BUNDLE_NAME "Farplay"
		MACOSX_BUNDLE_BUNDLE_VERSION "${PROJECT_VERSION}"
		MACOSX_BUNDLE_SHORT_VERSION_STRING "${PROJECT_VERSION}"
		XCODE_ATTRIBUTE_PRODUCT_BUNDLE_IDENTIFIER "${FARPLAY_BUNDLE_ID}"
		XCODE_ATTRIBUTE_TARGETED_DEVICE_FAMILY "1,2"
		XCODE_ATTRIBUTE_CODE_SIGNING_ALLOWED "NO"
		XCODE_ATTRIBUTE_CODE_SIGN_IDENTITY ""
		XCODE_ATTRIBUTE_ENABLE_BITCODE "NO")
	target_link_libraries(farplay PRIVATE farplay_core)
else()
	if(WIN32)
		configure_file(platform/windows/farplay.rc.in "${CMAKE_CURRENT_BINARY_DIR}/farplay.rc" @ONLY)
		add_executable(farplay WIN32 src/main.cpp "${CMAKE_CURRENT_BINARY_DIR}/farplay.rc")
		# So the resource compiler finds the icon
		set_source_files_properties("${CMAKE_CURRENT_BINARY_DIR}/farplay.rc" PROPERTIES
			INCLUDE_DIRECTORIES "${CMAKE_CURRENT_SOURCE_DIR}/platform/windows")
	else()
		add_executable(farplay src/main.cpp)
	endif()
	set_target_properties(farplay PROPERTIES OUTPUT_NAME Farplay)
	target_link_libraries(farplay PRIVATE farplay_core)
	install(TARGETS farplay RUNTIME DESTINATION bin)
endif()

if(FARPLAY_BUILD_TESTS AND NOT ANDROID AND NOT CMAKE_SYSTEM_NAME STREQUAL "iOS")
	enable_testing()
	add_subdirectory(tests)
endif()

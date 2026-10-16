cmake_minimum_required(VERSION 3.16)

# RmlUi declares an older cmake_minimum_required; CMake >= 4.0 removed policy
# compatibility below 3.5, so tell it we accept the 3.5 baseline.
if(CMAKE_VERSION VERSION_GREATER_EQUAL "4.0")
	set(CMAKE_POLICY_VERSION_MINIMUM 3.5 CACHE STRING "Minimum policy version for old subprojects" FORCE)
endif()

# RC is listed so the icon/version resource script is compiled by rc.exe.
project(SELauncher LANGUAGES CXX RC)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if(MSVC)
	# Keep all configurations on /MD so the single FreeType build links cleanly in every config.
	set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreadedDLL")
endif()

# ---------------------------------------------------------------------------
# Where the game lives. The launcher is installed beside hl2_launcher.exe and
# keeps its own resources in a SELauncher/ folder next to it.
# ---------------------------------------------------------------------------
set(SE_GAME_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../Source Advanced V1 - @PowerSiderS (PC)"
	CACHE PATH "Source Advanced game folder (contains hl2_launcher.exe)")

set(RMLUI_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party/RmlUi" CACHE PATH "Path to the RmlUi source tree (clone of mikke89/RmlUi)")

# ---------------------------------------------------------------------------
# FreeType - built beforehand into third_party/prefix (see third_party/README.md)
# ---------------------------------------------------------------------------
set(FREETYPE_INCLUDE_DIR_freetype2 "${CMAKE_CURRENT_SOURCE_DIR}/third_party/prefix/include/freetype2" CACHE PATH "FreeType include dir (ft2build.h)")
set(FREETYPE_INCLUDE_DIR_freetype "${CMAKE_CURRENT_SOURCE_DIR}/third_party/prefix/include" CACHE PATH "FreeType include dir")
set(FREETYPE_INCLUDE_DIRS "${CMAKE_CURRENT_SOURCE_DIR}/third_party/prefix/include/freetype2" CACHE PATH "FreeType include dirs (RmlUi font engine)")
set(FREETYPE_LIBRARY "${CMAKE_CURRENT_SOURCE_DIR}/third_party/prefix/lib/freetype.lib" CACHE FILEPATH "FreeType static library (Release)")
set(FREETYPE_LIBRARIES "${FREETYPE_LIBRARY}" CACHE FILEPATH "FreeType libraries")

# ---------------------------------------------------------------------------
# RmlUi as a static library via add_subdirectory
# ---------------------------------------------------------------------------
set(BUILD_SHARED_LIBS OFF CACHE BOOL "Build RmlUi as a static library" FORCE)
set(BUILD_SAMPLES OFF CACHE BOOL "Do not build RmlUi samples" FORCE)
set(BUILD_TESTING OFF CACHE BOOL "Do not build RmlUi tests" FORCE)
add_subdirectory("${RMLUI_DIR}" RmlUi)

# ---------------------------------------------------------------------------
# The release this build is. A fresh install records this as the version it
# already contains, so it MUST match the version you publish: if it lags
# behind, the launcher thinks it is older than the release it just installed
# and downloads that release all over again. Bump this one line when cutting a
# release; the notes text and the exe's file properties do not set it.
# ---------------------------------------------------------------------------
set(SE_LAUNCHER_VERSION "1.0.5" CACHE STRING
	"Launcher release version that this build reports as its own")

# The same value in the 1,0,5,0 form a VERSIONINFO resource wants.
string(REPLACE "." "," SE_LAUNCHER_VERSION_RC "${SE_LAUNCHER_VERSION}")
set(SE_LAUNCHER_VERSION_RC "${SE_LAUNCHER_VERSION_RC},0")

# ---------------------------------------------------------------------------
# Version resource: the icon path is substituted into a generated .rc.
# ---------------------------------------------------------------------------
file(TO_NATIVE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/resources/icon.ico" SEL_ICON_NATIVE)
string(REPLACE "\\" "\\\\" SEL_ICON_RC "${SEL_ICON_NATIVE}")
configure_file(
	"${CMAKE_CURRENT_SOURCE_DIR}/src/launcher.rc.in"
	"${CMAKE_CURRENT_BINARY_DIR}/launcher.rc"
	@ONLY)

configure_file(
	"${CMAKE_CURRENT_SOURCE_DIR}/src/prelauncher.rc.in"
	"${CMAKE_CURRENT_BINARY_DIR}/prelauncher.rc"
	@ONLY)

# ---------------------------------------------------------------------------
# The launcher's own release notes are compiled into the executable. Because
# they are part of this build, a launcher can never describe a version newer
# than itself, and nothing on disk can be edited to fabricate them.
# ---------------------------------------------------------------------------
# file(READ) runs at configure time only, so without this a notes edit would be
# ignored until someone happened to re-run cmake by hand. Setting the property
# makes the file a dependency of the build system itself: saving it re-runs the
# configure step, and the regenerated .gen.cpp then recompiles.
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
	"${CMAKE_CURRENT_SOURCE_DIR}/resources/launcher_notes.txt")
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/resources/launcher_notes.txt" SE_LAUNCHER_NOTES)
if(SE_LAUNCHER_NOTES MATCHES "\\)SE_NOTES\"")
	message(FATAL_ERROR "resources/launcher_notes.txt must not contain the raw string terminator )SE_NOTES\"")
endif()
configure_file(
	"${CMAKE_CURRENT_SOURCE_DIR}/src/LauncherNotes.gen.cpp.in"
	"${CMAKE_CURRENT_BINARY_DIR}/LauncherNotes.gen.cpp"
	@ONLY)

# ---------------------------------------------------------------------------
# The launcher executable
# ---------------------------------------------------------------------------
add_executable(SELauncher WIN32
	src/main.cpp
	src/App.cpp
	src/Config.cpp
	src/Json.cpp
	src/Launch.cpp
	src/Localization.cpp
	src/LauncherNotes.cpp
	src/LauncherNotes.h
	src/Manifest.cpp
	src/Manifest.h
	src/Net.cpp
	src/Net.h
	src/Platform.cpp
	src/Sha256.cpp
	src/Sha256.h
	src/Updates.cpp
	src/Updater.cpp
	src/Updater.h
	src/VideoPlayer.cpp
	src/RenderInterface_D3D11.cpp
	src/RenderInterface_D3D11.h
	src/VideoPlayer.h
	"${CMAKE_CURRENT_BINARY_DIR}/launcher.rc"
	"${CMAKE_CURRENT_BINARY_DIR}/LauncherNotes.gen.cpp"
	"${RMLUI_DIR}/Backends/RmlUi_Platform_Win32.cpp"
)

target_include_directories(SELauncher PRIVATE
	src
	"${RMLUI_DIR}/Backends"
	"${RMLUI_DIR}/Include"
)

# FFmpeg (LGPL shared DLLs, late-bound at runtime): only enabled when the
# vendored headers are present. The DLLs themselves are only *copied* next to
# the exe - the exe never links against them.
set(FFMPEG_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party/ffmpeg")
if(EXISTS "${FFMPEG_DIR}/include")
	target_include_directories(SELauncher PRIVATE "${FFMPEG_DIR}/include")
	target_compile_definitions(SELauncher PRIVATE SEL_HAS_FFMPEG=1)
endif()

target_compile_features(SELauncher PRIVATE cxx_std_17)

# Source and execution character set are UTF-8, matching RmlUi's string model.
if(MSVC)
	target_compile_options(SELauncher PRIVATE /utf-8)
endif()

target_link_libraries(SELauncher PRIVATE
	RmlCore
	d3d11 dxgi d3dcompiler dwmapi
	windowscodecs ole32 shell32 uuid
	winhttp bcrypt
)

# ---------------------------------------------------------------------------
# Deployment: keep the executable + a SELauncher/ resource folder together so
# the exact same layout works in the build tree and in the game folder.
# ---------------------------------------------------------------------------
add_custom_command(TARGET SELauncher POST_BUILD
	COMMAND "${CMAKE_COMMAND}" -E copy_directory
		"${CMAKE_CURRENT_SOURCE_DIR}/resources/ui"
		"$<TARGET_FILE_DIR:SELauncher>/SELauncher/ui"
	COMMENT "Copying launcher UI resources"
)

# Copy the FFmpeg shared DLLs (decoders only) + license next to the exe so the
# SELauncher/ layout is identical in the build tree and the game folder.
if(EXISTS "${FFMPEG_DIR}/bin")
	file(GLOB FFMPEG_DLLS
		"${FFMPEG_DIR}/bin/avcodec-*.dll"
		"${FFMPEG_DIR}/bin/avformat-*.dll"
		"${FFMPEG_DIR}/bin/avutil-*.dll"
		"${FFMPEG_DIR}/bin/swresample-*.dll"
		"${FFMPEG_DIR}/bin/swscale-*.dll")
	add_custom_command(TARGET SELauncher POST_BUILD
		COMMAND "${CMAKE_COMMAND}" -E make_directory
			"$<TARGET_FILE_DIR:SELauncher>/SELauncher"
		COMMAND "${CMAKE_COMMAND}" -E copy
			${FFMPEG_DLLS}
			"$<TARGET_FILE_DIR:SELauncher>/SELauncher"
		COMMAND "${CMAKE_COMMAND}" -E copy
			"${FFMPEG_DIR}/LICENSE.txt"
			"$<TARGET_FILE_DIR:SELauncher>/SELauncher/FFMPEG_LICENSE.txt"
		COMMENT "Deploying FFmpeg DLLs"
	)
endif()

if(EXISTS "${SE_GAME_DIR}/hl2_launcher.exe")
	add_custom_command(TARGET SELauncher POST_BUILD
		COMMAND "${CMAKE_COMMAND}" -E copy
			"$<TARGET_FILE:SELauncher>"
			"${SE_GAME_DIR}/SELauncher.exe"
		COMMAND "${CMAKE_COMMAND}" -E copy_directory
			"${CMAKE_CURRENT_SOURCE_DIR}/resources/ui"
			"${SE_GAME_DIR}/SELauncher/ui"
		COMMENT "Installing SE Launcher into the game folder"
	)
	if(EXISTS "${FFMPEG_DIR}/bin")
		add_custom_command(TARGET SELauncher POST_BUILD
			COMMAND "${CMAKE_COMMAND}" -E make_directory
				"${SE_GAME_DIR}/SELauncher"
			COMMAND "${CMAKE_COMMAND}" -E copy
				${FFMPEG_DLLS}
				"${SE_GAME_DIR}/SELauncher"
			COMMAND "${CMAKE_COMMAND}" -E copy
				"${FFMPEG_DIR}/LICENSE.txt"
				"${SE_GAME_DIR}/SELauncher/FFMPEG_LICENSE.txt"
			COMMENT "Installing FFmpeg DLLs into the game folder"
		)
	endif()
endif()

# ---------------------------------------------------------------------------
# The pre-launcher (installer). A separate program that copies SELauncher.exe
# + the SELauncher/ assets (built by the SELauncher target, which therefore has
# to run first) into a folder the user picks, writes the config and starts the
# launcher. Both executables land in the same output folder, which *is* the
# distribution layout:
#     PreLauncher.exe
#     SELauncher.exe
#     SELauncher/
# ---------------------------------------------------------------------------
add_executable(PreLauncher WIN32
	src/PreLauncherMain.cpp
	src/PreLauncher.cpp
	src/PreLauncher.h
	src/Config.cpp
	src/Json.cpp
	src/Localization.cpp
	src/Platform.cpp
	# The installer writes the fresh config, so it has to know which version the
	# launcher it is copying was cut as: without these it would stamp the
	# default and the installed launcher would fetch that release all over.
	src/LauncherNotes.cpp
	src/Updates.cpp
	"${CMAKE_CURRENT_BINARY_DIR}/LauncherNotes.gen.cpp"
	src/RenderInterface_D3D11.cpp
	src/RenderInterface_D3D11.h
	src/VideoPlayer.h
	"${CMAKE_CURRENT_BINARY_DIR}/prelauncher.rc"
	"${RMLUI_DIR}/Backends/RmlUi_Platform_Win32.cpp"
)

target_include_directories(PreLauncher PRIVATE
	src
	"${RMLUI_DIR}/Backends"
	"${RMLUI_DIR}/Include"
)

target_compile_features(PreLauncher PRIVATE cxx_std_17)

if(MSVC)
	target_compile_options(PreLauncher PRIVATE /utf-8)
endif()

target_link_libraries(PreLauncher PRIVATE
	RmlCore
	d3d11 dxgi d3dcompiler dwmapi
	windowscodecs ole32 shell32 uuid
)

# The installer ships beside the launcher it installs.
add_dependencies(PreLauncher SELauncher)

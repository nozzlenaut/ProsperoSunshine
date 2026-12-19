
include(ExternalProject)

set(OPENSSL_INSTALL_DIR "${CMAKE_CURRENT_BINARY_DIR}/openssl-install-prefix")

unset(OPENSSL_OS_COMPILER)
unset(OPENSSL_CONFIG_EXTRA_ARGS)
unset(OPENSSL_BUILD_ENV)

if(ANDROID_ABI)
	if(ANDROID_ABI STREQUAL "armeabi-v7a")
		set(OPENSSL_OS_COMPILER "android-arm")
	elseif(ANDROID_ABI STREQUAL "arm64-v8a")
		set(OPENSSL_OS_COMPILER "android-arm64")
	elseif(ANDROID_ABI STREQUAL "x86")
		set(OPENSSL_OS_COMPILER "android-x86")
	elseif(ANDROID_ABI STREQUAL "x86_64")
		set(OPENSSL_OS_COMPILER "android-x86_64")
	endif()

	# Android's legacy CMake toolchain can set CMAKE_SYSTEM_VERSION to 1.
	# Use the actual NDK API level from the Gradle-selected platform.
	if(ANDROID_PLATFORM MATCHES "^android-([0-9]+)$")
		set(OPENSSL_ANDROID_API "${CMAKE_MATCH_1}")
	elseif(ANDROID_PLATFORM_LEVEL MATCHES "^[0-9]+$")
		set(OPENSSL_ANDROID_API "${ANDROID_PLATFORM_LEVEL}")
	elseif(ANDROID_NATIVE_API_LEVEL MATCHES "^[0-9]+$")
		set(OPENSSL_ANDROID_API "${ANDROID_NATIVE_API_LEVEL}")
	elseif(CMAKE_C_COMPILER_TARGET MATCHES "android([0-9]+)$")
		set(OPENSSL_ANDROID_API "${CMAKE_MATCH_1}")
	else()
		message(FATAL_ERROR "Unable to determine Android API for OpenSSL")
	endif()
	if(OPENSSL_ANDROID_API LESS 21)
		message(FATAL_ERROR "Invalid OpenSSL Android API: ${OPENSSL_ANDROID_API}")
	endif()
	message(STATUS "OpenSSL Android target: ${OPENSSL_OS_COMPILER}, API ${OPENSSL_ANDROID_API}")
	set(OPENSSL_CONFIG_EXTRA_ARGS "-D__ANDROID_API__=${OPENSSL_ANDROID_API}")
	get_filename_component(ANDROID_NDK_BIN_PATH "${CMAKE_C_COMPILER}" DIRECTORY)
	# OpenSSL 3 checks ROOT and NDK, not HOME. Override all three because the
	# runner may have another NDK in its environment.
	set(OPENSSL_BUILD_ENV "ANDROID_NDK_ROOT=${ANDROID_NDK}" "ANDROID_NDK=${ANDROID_NDK}"
		"ANDROID_NDK_HOME=${ANDROID_NDK}" "PATH=${ANDROID_NDK_BIN_PATH}:$ENV{PATH}")
else()
	if(UNIX AND NOT APPLE AND CMAKE_SIZEOF_VOID_P STREQUAL "8")
		set(OPENSSL_OS_COMPILER "linux-x86_64")
	endif()
endif()

if(NOT OPENSSL_OS_COMPILER)
	message(FATAL_ERROR "Failed to match OPENSSL_OS_COMPILER")
endif()

find_program(MAKE_EXE NAMES gmake make)
ExternalProject_Add(OpenSSL-ExternalProject
		URL https://github.com/openssl/openssl/releases/download/openssl-3.5.10/openssl-3.5.10.tar.gz
		URL_HASH SHA256=809c73022dfbda5dc7c6c6908cb838d59cbbace61c02f4e6b5cbf0b3c456ca03
		INSTALL_DIR "${OPENSSL_INSTALL_DIR}"
		BUILD_BYPRODUCTS "${OPENSSL_INSTALL_DIR}/lib/libcrypto.a"
		CONFIGURE_COMMAND ${CMAKE_COMMAND} -E env ${OPENSSL_BUILD_ENV}
			"<SOURCE_DIR>/Configure" "--prefix=<INSTALL_DIR>" --libdir=lib no-shared no-module no-tests no-legacy -fPIC ${OPENSSL_CONFIG_EXTRA_ARGS} "${OPENSSL_OS_COMPILER}"
		BUILD_COMMAND ${CMAKE_COMMAND} -E env ${OPENSSL_BUILD_ENV} "${MAKE_EXE}" -j4 build_libs
		INSTALL_COMMAND ${CMAKE_COMMAND} -E env ${OPENSSL_BUILD_ENV} "${MAKE_EXE}" install_dev)

add_library(OpenSSL_Crypto INTERFACE)
add_dependencies(OpenSSL_Crypto OpenSSL-ExternalProject)
# Link the archive explicitly so Android can never resolve an unrelated libcrypto.
target_link_libraries(OpenSSL_Crypto INTERFACE "${OPENSSL_INSTALL_DIR}/lib/libcrypto.a" ${CMAKE_DL_LIBS})
target_include_directories(OpenSSL_Crypto INTERFACE "${OPENSSL_INSTALL_DIR}/include")

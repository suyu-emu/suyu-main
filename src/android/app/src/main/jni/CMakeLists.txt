# SPDX-FileCopyrightText: Copyright 2026 suyu Emulator Project
# SPDX-License-Identifier: GPL-3.0-or-later

# SPDX-FileCopyrightText: 2023 yuzu Emulator Project
# SPDX-License-Identifier: GPL-2.0-or-later

# The emulator core runs in a dedicated backend process. The backend is built as
# an executable that is packaged like a shared library (libsuyu.so inside
# jniLibs) and launched by the frontend process via fork + fexecve; the two
# processes talk over a socketpair using length-prefixed protobuf frames.
set(CMAKE_EXECUTABLE_SUFFIX ".so")

# --- Protobuf (lite runtime) for the IPC schema ---------------------------
# protobuf is pinned to v21.12 in cpmfile.json — the last release before the
# abseil dependency was introduced, which keeps the Android cross build small.
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

AddJsonPackage(NAME protobuf
    FORCE_BUNDLED_PACKAGE ON
    OPTIONS
        "protobuf_BUILD_TESTS OFF"
        "protobuf_BUILD_PROTOC_BINARIES OFF"
        "protobuf_BUILD_LIBPROTOC OFF"
        "protobuf_WITH_ZLIB OFF"
)

# suyu compiles with -Werror=all, which protobuf 21.12 violates in several
# places (unused helpers, sign-compare). Silence warnings entirely for the
# third-party protobuf target; suyu's own targets keep the strict flags.
if (TARGET libprotobuf-lite)
    target_compile_options(libprotobuf-lite PRIVATE -w)
endif()

# protoc for the host machine, resolved as a Maven artifact (aliyun mirror).
if (NOT DEFINED SUYU_PROTOC_EXE)
    if (CMAKE_HOST_SYSTEM_NAME STREQUAL "Windows")
        set(_protoc_artifact "protoc-3.21.12-windows-x86_64.exe")
    elseif (CMAKE_HOST_SYSTEM_NAME STREQUAL "Darwin")
        set(_protoc_artifact "protoc-3.21.12-osx-x86_64.exe")
    else ()
        set(_protoc_artifact "protoc-3.21.12-linux-x86_64.exe")
    endif ()
    set(SUYU_PROTOC_EXE "${CMAKE_BINARY_DIR}/${_protoc_artifact}")
    if (NOT EXISTS "${SUYU_PROTOC_EXE}")
        file(DOWNLOAD
            "https://maven.aliyun.com/repository/central/com/google/protobuf/protoc/3.21.12/${_protoc_artifact}"
            "${SUYU_PROTOC_EXE}"
            STATUS _protoc_status
            SHOW_PROGRESS)
        if (NOT _protoc_status MATCHES "^0;")
            file(REMOVE "${SUYU_PROTOC_EXE}")
            message(FATAL_ERROR "Failed to download protoc: ${_protoc_status}")
        endif ()
    endif ()
endif ()

set(SUYU_IPC_PROTO "${CMAKE_CURRENT_SOURCE_DIR}/../proto/suyu_ipc.proto")
set(SUYU_IPC_PROTO_GEN "${CMAKE_CURRENT_BINARY_DIR}/proto_gen")
file(MAKE_DIRECTORY "${SUYU_IPC_PROTO_GEN}")
add_custom_command(
    OUTPUT "${SUYU_IPC_PROTO_GEN}/suyu_ipc.pb.cc" "${SUYU_IPC_PROTO_GEN}/suyu_ipc.pb.h"
    COMMAND "${SUYU_PROTOC_EXE}"
            "--cpp_out=${SUYU_IPC_PROTO_GEN}"
            "--proto_path=${CMAKE_CURRENT_SOURCE_DIR}/../proto"
            "${SUYU_IPC_PROTO}"
    DEPENDS "${SUYU_IPC_PROTO}"
    COMMENT "Generating C++ protobuf sources for suyu_ipc.proto"
    VERBATIM
)

add_executable(libsuyu
    main.cpp

    fs_android.cpp
    fs_android.h
    applets/software_keyboard.cpp
    applets/software_keyboard.h

    emu_window/emu_window.cpp
    emu_window/emu_window.h
    emu_window/backend_window.cpp
    emu_window/backend_window.h
    binder.h
    native_types.h
    android_protocol.h
    ipc_transport.h
    ipc_converters.h
    ipc_converters.cpp
    backend_dispatch.h
    backend_dispatch.cpp
    frontend_client.h
    "${SUYU_IPC_PROTO_GEN}/suyu_ipc.pb.cc"
    "${SUYU_IPC_PROTO_GEN}/suyu_ipc.pb.h"
    native.cpp
    native.h
    native_config.cpp
    native_freedreno.cpp
    android_settings.cpp
    game_metadata.cpp
    native_log.cpp
    android_config.cpp
    android_config.h
    android_input.cpp
    native_input.cpp
    multiplayer.cpp
    multiplayer.h
)
target_compile_options(libsuyu PRIVATE -I${CMAKE_CURRENT_SOURCE_DIR})
target_include_directories(libsuyu PRIVATE
    "${SUYU_IPC_PROTO_GEN}"
    "${CMAKE_CURRENT_SOURCE_DIR}/../proto"
)
target_link_libraries(libsuyu PRIVATE audio_core common core input_common frontend_common video_core Vulkan::Headers oboe)
target_link_libraries(libsuyu PRIVATE android camera2ndk EGL glad jnigraphics log mediandk)
target_link_libraries(libsuyu PRIVATE protobuf::libprotobuf-lite)
target_link_libraries(libsuyu PRIVATE ${FFmpeg_LIBRARIES} OpenSSL::SSL cpp-jwt::cpp-jwt)
if (ARCHITECTURE_arm64)
    target_link_libraries(libsuyu PRIVATE adrenotools)
endif ()

# The preload library is added by a later stage; link it only when available.
if (TARGET preload)
    target_link_libraries(libsuyu PRIVATE preload)
endif ()

if (ENABLE_UPDATE_CHECKER)
    target_compile_definitions(libsuyu PUBLIC ENABLE_UPDATE_CHECKER)
endif ()

target_link_options(libsuyu PRIVATE "-Wl,-Bsymbolic")

set(CPACK_PACKAGE_EXECUTABLES ${CPACK_PACKAGE_EXECUTABLES} libsuyu)

# The frontend (APK) process only needs the thin JNI-to-socket shim.
add_library(yuzu-android SHARED
    android_protocol.h
    android_jni.cpp
)
target_link_libraries(yuzu-android PRIVATE android)

set(CPACK_PACKAGE_EXECUTABLES ${CPACK_PACKAGE_EXECUTABLES} yuzu-android)

cmake_minimum_required(VERSION 3.16)
project(vita_runtime CXX C ASM)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# ---- JS engine ------------------------------------------------------------------
# JS_ENGINE=QUICKJS (default) or V8. The V8 build compiles the same runtime
# against a QuickJS-API shim (src/v8shim) and links a prebuilt V8:
#   V8_DIR = V8 checkout (its include/ is used), V8_LIB = libv8_monolith.a / libv8_vita.a
set(JS_ENGINE "QUICKJS" CACHE STRING "QUICKJS or V8")

if(JS_ENGINE STREQUAL "V8")
    if(NOT V8_DIR OR NOT V8_LIB)
        message(FATAL_ERROR "JS_ENGINE=V8 needs -DV8_DIR=<v8 checkout> and -DV8_LIB=<libv8 archive>")
    endif()
    add_library(jsengine STATIC
        src/v8shim/quickjs_v8.cc
        src/v8shim/quickjs_only_stubs.cpp
    )
    target_include_directories(jsengine PUBLIC ${CMAKE_SOURCE_DIR}/src/v8shim ${CMAKE_SOURCE_DIR}/src)
    target_include_directories(jsengine PRIVATE ${V8_DIR} ${V8_DIR}/include)
    target_compile_features(jsengine PRIVATE cxx_std_20)
    set_source_files_properties(src/v8shim/quickjs_v8.cc PROPERTIES COMPILE_OPTIONS "-std=gnu++20;-fno-rtti")
    target_link_libraries(jsengine PUBLIC ${V8_LIB})
    if(VITA)
        target_compile_definitions(jsengine PRIVATE V8_TARGET_ARCH_ARM V8_VITA=1 VITA)
    else()
        target_link_libraries(jsengine PUBLIC pthread dl)
    endif()
    set(RUNTIME_ENGINE_SOURCES
        src/v8_fast_runtime.cc
    )
    set_source_files_properties(src/v8_fast_runtime.cc PROPERTIES COMPILE_OPTIONS "-std=gnu++20;-fno-rtti")
else()
    set(QUICKJS_DIR ${CMAKE_SOURCE_DIR}/third_party/quickjs)
    file(STRINGS "${QUICKJS_DIR}/VERSION" QUICKJS_VERSION LIMIT_COUNT 1)
    if(NOT QUICKJS_VERSION)
        message(FATAL_ERROR "Unable to read QuickJS VERSION")
    endif()
    set(QUICKJS_SOURCES
        ${QUICKJS_DIR}/quickjs.c
        ${QUICKJS_DIR}/libregexp.c
        ${QUICKJS_DIR}/libunicode.c
        ${QUICKJS_DIR}/cutils.c
        ${QUICKJS_DIR}/dtoa.c
    )
    add_library(jsengine STATIC ${QUICKJS_SOURCES})
    target_include_directories(jsengine PUBLIC ${QUICKJS_DIR})
    target_compile_definitions(jsengine PUBLIC CONFIG_VERSION="${QUICKJS_VERSION}")
    target_compile_options(jsengine PRIVATE -O2 -fwrapv -fno-strict-aliasing -D_GNU_SOURCE)
    # keep the old target name for tools that link it directly
    add_library(quickjs ALIAS jsengine)
    set(RUNTIME_ENGINE_SOURCES
        src/lazy_json.cpp
        src/mv_natives.cpp
        src/mv_sprite_natives.cpp
        src/mv_interp_natives.cpp
    )
endif()

# ---- runtime lib --------------------------------------------------------------
add_library(runtime STATIC
    src/canvas2d.cpp
    src/apng_player.cpp
    src/jsbridge.cpp
    src/host_fs.cpp
    ${RUNTIME_ENGINE_SOURCES}
)
target_include_directories(runtime PUBLIC
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/third_party/stb
)
if(JS_ENGINE STREQUAL "V8")
    target_include_directories(runtime PRIVATE ${V8_DIR} ${V8_DIR}/include)
    if(VITA)
        target_compile_definitions(runtime PRIVATE V8_TARGET_ARCH_ARM V8_VITA=1)
    endif()
endif()
target_link_libraries(runtime PUBLIC jsengine png z webp)
if(VITA)
    target_link_libraries(runtime PUBLIC sharpyuv)
    target_sources(runtime PRIVATE
        src/vita_mem.cpp
        src/vita_render_thread.cpp
        src/vita_canvas_backend.cpp
        src/vita_effekseer.cpp
        src/vita_shader_binary.cpp
        src/vita_ime.cpp
        src/vita_rescue.cpp
        src/audio.cpp
        src/video.cpp
        src/mp4_audio.cpp
        src/mp4_video.cpp
    )
    target_compile_definitions(runtime PUBLIC VITA)
    # WebM movies (VP8/VP9, Opus/Vorbis): decoder-only FFmpeg from
    # scripts/bootstrap-ffmpeg-webm-vita.sh.
    if(MVMZ_FFMPEG_PREFIX)
        target_sources(runtime PRIVATE src/webm_movie.cpp)
        # FFmpeg's structs have int-sized enums (the Vita toolchain's are short).
        set_source_files_properties(src/webm_movie.cpp PROPERTIES COMPILE_OPTIONS "-fno-short-enums")
        target_compile_definitions(runtime PRIVATE HARDRPG_WEBM)
        target_include_directories(runtime PRIVATE "${MVMZ_FFMPEG_PREFIX}/include")
        target_link_libraries(runtime PUBLIC
            "${MVMZ_FFMPEG_PREFIX}/lib/libavformat.a"
            "${MVMZ_FFMPEG_PREFIX}/lib/libavcodec.a"
            "${MVMZ_FFMPEG_PREFIX}/lib/libswresample.a"
            "${MVMZ_FFMPEG_PREFIX}/lib/libavutil.a"
            m)
    endif()
    if(EFFEKSEER_DIR AND EFFEKSEER_LIB)
        target_compile_definitions(runtime PRIVATE HARDRPG_EFFEKSEER)
        target_include_directories(runtime PRIVATE "${EFFEKSEER_DIR}/Dev/Cpp/Effekseer")
        target_link_libraries(runtime PUBLIC "${EFFEKSEER_LIB}")
        set_source_files_properties(src/vita_effekseer.cpp PROPERTIES COMPILE_OPTIONS "-fno-rtti")
    endif()
endif()

# ---- host binary ----------------------------------------------------------------
if(NOT VITA)
    find_package(SDL2 REQUIRED)
    find_package(OpenGL REQUIRED)
    add_executable(vita_runtime_host src/main.cpp)
    target_include_directories(vita_runtime_host PRIVATE
        ${SDL2_INCLUDE_DIRS}
        ${OPENGL_INCLUDE_DIR}
    )
    target_link_libraries(vita_runtime_host PRIVATE
        runtime
        ${SDL2_LIBRARIES}
        ${OPENGL_LIBRARIES}
        m pthread dl
    )
    target_compile_options(vita_runtime_host PRIVATE -O2 -g)
    target_link_options(vita_runtime_host PRIVATE -Wl,--no-as-needed)

  # Canvas paths need no JS engine: the canvas code and its CPU drawing only.
  enable_testing()
  add_executable(canvas_paths_test tests/test_canvas_paths.cpp src/canvas2d.cpp src/apng_player.cpp)
  target_include_directories(canvas_paths_test PRIVATE src third_party/stb)
  target_link_libraries(canvas_paths_test PRIVATE png z m pthread)
  add_test(NAME canvas_paths COMMAND canvas_paths_test)
  add_executable(canvas_effects_test tests/test_canvas_effects.cpp src/canvas2d.cpp src/apng_player.cpp)
  target_include_directories(canvas_effects_test PRIVATE src third_party/stb)
  target_link_libraries(canvas_effects_test PRIVATE png z m pthread)
  add_test(NAME canvas_effects COMMAND canvas_effects_test)

  if(JS_ENGINE STREQUAL "V8")
    enable_testing()
    add_executable(v8_external_string_test tests/test_v8_external_string.cpp)
    target_link_libraries(v8_external_string_test PRIVATE runtime z m pthread dl)
    add_test(NAME v8_external_string COMMAND v8_external_string_test)
  endif()
  if(NOT JS_ENGINE STREQUAL "V8")
    add_executable(gc_repro src/gc_repro.cpp)
    target_include_directories(gc_repro PRIVATE ${SDL2_INCLUDE_DIRS})
    target_link_libraries(gc_repro PRIVATE runtime m pthread dl)
    target_compile_options(gc_repro PRIVATE -O0 -g)

    enable_testing()
    add_executable(canvas_resize_memory_test tests/test_canvas_resize_memory.cpp)
    target_link_libraries(canvas_resize_memory_test PRIVATE runtime m pthread dl)
    add_test(NAME canvas_resize_memory COMMAND canvas_resize_memory_test)
    add_executable(canvas_reset_test tests/test_canvas_reset.cpp)
    target_link_libraries(canvas_reset_test PRIVATE runtime z m pthread dl)
    add_test(NAME canvas_reset COMMAND canvas_reset_test)
    add_executable(image_preupload_test tests/test_image_preupload.cpp)
    target_link_libraries(image_preupload_test PRIVATE runtime m pthread dl)
    add_test(NAME image_preupload COMMAND image_preupload_test)
    add_executable(canvas_backing_test tests/test_canvas_backing.cpp)
    target_link_libraries(canvas_backing_test PRIVATE runtime z m pthread dl)
    add_test(NAME canvas_backing COMMAND canvas_backing_test)
    add_executable(lazy_json_test tests/test_lazy_json.cpp)
    target_link_libraries(lazy_json_test PRIVATE runtime z m pthread dl)
    add_test(NAME lazy_json COMMAND lazy_json_test)
    add_executable(mz_context_lifetime_test tests/test_mz_context_lifetime.cpp)
    target_link_libraries(mz_context_lifetime_test PRIVATE runtime z m pthread dl)
    add_test(NAME mz_context_lifetime COMMAND mz_context_lifetime_test
        "${CMAKE_SOURCE_DIR}/src/mz/mz_adapter_early.js")
  endif()
endif()

# ---- Vita build -----------------------------------------------------------------
if(VITA)
    # Keep the SDK selected by the toolchain across automatic reconfiguration.
    # Reading the shell environment here can silently link a different SDK.
    get_property(VITASDK CACHE VITASDK PROPERTY VALUE)
    set(VITAGL_LOCAL "$ENV{VITAGL_LOCAL}" CACHE PATH
        "Directory containing the optional local libvitaGL.a")

    # GCC detects pthread support through weak references (pthread_cancel on
    # newlib targets). Plain -lpthread can omit those archive members and make
    # std::mutex skip locking. VitaSDK's -pthread mode retains the complete API.
    add_library(vita_pthreads INTERFACE)
    target_compile_options(vita_pthreads INTERFACE -pthread)
    target_link_options(vita_pthreads INTERFACE -pthread)
    target_link_libraries(runtime PRIVATE vita_pthreads)

    add_executable(vita_pthread_check.elf EXCLUDE_FROM_ALL tests/native/pthread_vita.cpp)
    target_link_libraries(vita_pthread_check.elf PRIVATE vita_pthreads SceLibKernel_stub)

    # VitaSDK 2026.08 ships vitaShaRK v1.5. Build the API-compatible
    # compatibility copy that backports shark_init_simple(), allowing
    # Vita3K to load libshacccg without SceShaccCgExt stealing the
    # immediate GXM context before vitaGL initializes.
    add_library(vitashark_compat STATIC
        third_party/vitashark/vitashark.c
    )
    target_include_directories(vitashark_compat PUBLIC
        ${CMAKE_SOURCE_DIR}/third_party/vitashark
        ${VITASDK}/arm-vita-eabi/include
    )
    target_compile_options(vitashark_compat PRIVATE
        -O2 -ffast-math -mtune=cortex-a9 -mfpu=neon -ftree-vectorize
    )
    # Upstream vitaShaRK switch: compile out the SceShaccCgExt dependency.
    # All game shaders are precompiled to GXP at build time and the bundled
    # vitaGL build never starts the shader compiler, so the Ext hooks are
    # dead weight; worse, on Vita3K they steal the single immediate GXM
    # context (see above). Dropping them also lets older SDKs without the
    # SceShaccCgExt stub link. No game-visible behavior change: the runtime
    # never calls shark_init directly (vitaGL owns it) and compiler output
    # is unused with offline shaders.
    target_compile_definitions(vitashark_compat PRIVATE DISABLE_SHACCCG_EXTENSIONS)
    set(VITA_TITLE "MV-MZ Test")
    set(VITA_TITLE_ID "HRPGMVZ01")
    # V8 needs a 16 MB JIT code block on top of the heap: extended memory mode
    # (about 109 MB more), as HardRPG uses.
    set(VITA_SFO_EXTRA)
    if(JS_ENGINE STREQUAL "V8")
        set(VITA_SFO_EXTRA -d ATTRIBUTE2=12)
    endif()
    # Optional crash catcher modules (src/fault_helper): the runtime loads
    # the first one this Vita's kubridge accepts, or runs without one.
    # The two *_fake* builds are for device tests of a refused helper.
    set(HRPG_FAULT_VARIANTS
        "hrpg_fault|"
        "hrpg_fault_old|HRPG_FAULT_OLD_API"
        "hrpg_fault_fakefunc|HRPG_FAULT_FAKE_FUNC"
        "hrpg_fault_fakelib|HRPG_FAULT_FAKE_LIB")
    set(HRPG_FAULT_SELFS)
    foreach(_v ${HRPG_FAULT_VARIANTS})
        string(REPLACE "|" ";" _parts "${_v}")
        list(GET _parts 0 _name)
        list(LENGTH _parts _n)
        add_executable(${_name}.elf src/fault_helper/hrpg_fault.c src/fault_helper/fake_imports.S)
        target_include_directories(${_name}.elf PRIVATE ${VITASDK}/arm-vita-eabi/include)
        if(_n GREATER 1)
            list(GET _parts 1 _def)
            if(_def)
                target_compile_definitions(${_name}.elf PRIVATE ${_def})
            endif()
        endif()
        target_compile_options(${_name}.elf PRIVATE -O2 -fno-builtin)
        target_link_options(${_name}.elf PRIVATE -nostdlib -nostartfiles -Wl,-q)
        target_link_libraries(${_name}.elf PRIVATE kubridge_stub SceLibKernel_stub gcc)
        add_custom_command(OUTPUT ${CMAKE_BINARY_DIR}/${_name}.suprx
            COMMAND ${VITASDK}/bin/vita-elf-create -e ${CMAKE_SOURCE_DIR}/src/fault_helper/exports.yml
                    $<TARGET_FILE:${_name}.elf> ${CMAKE_BINARY_DIR}/${_name}.velf
            COMMAND ${VITASDK}/bin/vita-make-fself ${CMAKE_BINARY_DIR}/${_name}.velf
                    ${CMAKE_BINARY_DIR}/${_name}.suprx
            DEPENDS ${_name}.elf ${CMAKE_SOURCE_DIR}/src/fault_helper/exports.yml
            COMMENT "Creating ${_name}.suprx")
        add_custom_target(${_name}.suprx-self DEPENDS ${CMAKE_BINARY_DIR}/${_name}.suprx)
        list(APPEND HRPG_FAULT_SELFS ${_name}.suprx)
    endforeach()

    add_executable(vita_runtime_vita.elf
        src/vita_main.cpp
        $<$<STREQUAL:${JS_ENGINE},V8>:src/vita_v8_sync_wrap.cpp>
    )
    # vita-elf-create appends ~4 KB of module info after the code segment,
    # which ld ends wherever the code does; the data segment starts at the
    # next 64 KB boundary. When the code ends just short of that boundary
    # there is no room, so build-mvmz-vita.sh relinks with this many bytes
    # of read-only padding to move the data segment one boundary further.
    set(MVMZ_TEXT_PAD 0 CACHE STRING "Read-only bytes added so vita-elf-create has room after the code segment")
    if(MVMZ_TEXT_PAD GREATER 0)
        set(_pad_src ${CMAKE_BINARY_DIR}/mvmz_text_pad.c)
        file(WRITE ${_pad_src}
            "__attribute__((used)) const unsigned char hrpg_mvmz_text_pad[${MVMZ_TEXT_PAD}] = {1};\n")
        target_sources(vita_runtime_vita.elf PRIVATE ${_pad_src})
        # Referenced so --gc-sections keeps it.
        target_link_options(vita_runtime_vita.elf PRIVATE -Wl,-u,hrpg_mvmz_text_pad)
    endif()
    target_include_directories(vita_runtime_vita.elf PRIVATE
        ${CMAKE_SOURCE_DIR}/third_party/vitashark
        ${VITASDK}/arm-vita-eabi/include
    )
    # Local vitaGL override for SDKs whose bundled libvitaGL.a predates the
    # Vita3K patches (HAVE_VITA3K_SUPPORT + no shader-compiler context grab).
    # Set VITAGL_LOCAL to a dir containing libvitaGL.a; it is searched first.
    if(VITAGL_LOCAL)
        target_link_directories(vita_runtime_vita.elf PRIVATE
            ${VITAGL_LOCAL}
        )
    endif()
    target_link_directories(vita_runtime_vita.elf PRIVATE
        ${VITASDK}/arm-vita-eabi/lib
    )
    target_link_libraries(vita_runtime_vita.elf PRIVATE
        runtime
        jsengine
        z
        vitaGL
        mathneon
        vita_pthreads
        SceDisplay_stub
        SceGxm_stub
        SceDmacmgrForDriver_stub
        SceKernelDmacMgr_stub
        vitashark_compat
        taihen_stub
        SceShaccCg_stub
        SceCtrl_stub
        SceAppMgr_stub
        SceAppUtil_stub
        SceCommonDialog_stub
        SceIme_stub
        SceTouch_stub
        SceHid_stub
        SceAudio_stub
        SceAvPlayer_stub
        SceAudiodec_stub
        SceVideodec_stub
        SceSysmodule_stub
        SceIofilemgr_stub
        ScePower_stub
        SceNet_stub
        SceNetCtl_stub
        ScePgf_stub
        SceLibKernel_stub
        SceFiber_stub
        SceMotion_stub
        m
    )
    # exceptions ON: QuickJS throws InternalError on OOM; with
    # -fno-exceptions that path aborts the process instead
    target_compile_options(vita_runtime_vita.elf PRIVATE -O2 -g -fno-rtti)
    target_link_options(vita_runtime_vita.elf PRIVATE
        -Wl,--wrap=sceGxmCreateContext
        -Wl,--wrap=sceCommonDialogUpdate
        -Wl,--wrap=abort
        -Wl,-u,pthread_cancel
    )
    if(JS_ENGINE STREQUAL "V8")
        target_link_options(vita_runtime_vita.elf PRIVATE
            -Wl,--wrap=_ZN2v84base5MutexC1Ev
            -Wl,--wrap=_ZN2v84base5MutexC2Ev
            -Wl,--wrap=_ZN2v84base5MutexD1Ev
            -Wl,--wrap=_ZN2v84base5MutexD2Ev
            -Wl,--wrap=_ZN2v84base5Mutex4LockEv
            -Wl,--wrap=_ZN2v84base5Mutex6UnlockEv
            -Wl,--wrap=_ZN2v84base5Mutex7TryLockEv
            -Wl,--wrap=_ZN2v84base14RecursiveMutexC1Ev
            -Wl,--wrap=_ZN2v84base14RecursiveMutexC2Ev
            -Wl,--wrap=_ZN2v84base14RecursiveMutexD1Ev
            -Wl,--wrap=_ZN2v84base14RecursiveMutexD2Ev
            -Wl,--wrap=_ZN2v84base14RecursiveMutex4LockEv
            -Wl,--wrap=_ZN2v84base14RecursiveMutex6UnlockEv
            -Wl,--wrap=_ZN2v84base14RecursiveMutex7TryLockEv
            -Wl,--wrap=_ZN2v84base11SharedMutexC1Ev
            -Wl,--wrap=_ZN2v84base11SharedMutexC2Ev
            -Wl,--wrap=_ZN2v84base11SharedMutexD1Ev
            -Wl,--wrap=_ZN2v84base11SharedMutexD2Ev
            -Wl,--wrap=_ZN2v84base11SharedMutex10LockSharedEv
            -Wl,--wrap=_ZN2v84base11SharedMutex12UnlockSharedEv
            -Wl,--wrap=_ZN2v84base11SharedMutex13LockExclusiveEv
            -Wl,--wrap=_ZN2v84base11SharedMutex15UnlockExclusiveEv
            -Wl,--wrap=_ZN2v84base11SharedMutex13TryLockSharedEv
            -Wl,--wrap=_ZN2v84base11SharedMutex16TryLockExclusiveEv
            -Wl,--wrap=_ZN2v84base17ConditionVariableC1Ev
            -Wl,--wrap=_ZN2v84base17ConditionVariableC2Ev
            -Wl,--wrap=_ZN2v84base17ConditionVariableD1Ev
            -Wl,--wrap=_ZN2v84base17ConditionVariableD2Ev
            -Wl,--wrap=_ZN2v84base17ConditionVariable9NotifyOneEv
            -Wl,--wrap=_ZN2v84base17ConditionVariable9NotifyAllEv
            -Wl,--wrap=_ZN2v84base17ConditionVariable4WaitEPNS0_5MutexE
            -Wl,--wrap=_ZN2v84base17ConditionVariable7WaitForEPNS0_5MutexERKNS0_9TimeDeltaE
            -Wl,--wrap=_ZN2v84base9SemaphoreC1Ei
            -Wl,--wrap=_ZN2v84base9SemaphoreC2Ei
            -Wl,--wrap=_ZN2v84base9SemaphoreD1Ev
            -Wl,--wrap=_ZN2v84base9SemaphoreD2Ev
            -Wl,--wrap=_ZN2v84base9Semaphore6SignalEv
            -Wl,--wrap=_ZN2v84base9Semaphore4WaitEv
            -Wl,--wrap=_ZN2v84base9Semaphore7WaitForERKNS0_9TimeDeltaE
        )
    endif()
    target_compile_definitions(vita_runtime_vita.elf PRIVATE VITA)
    if(HARDRPG_SRC AND HARDRPG_DEPS)
        set(HARDRPG_LAUNCHER_NAMES
            model ui save_backups achievements achievement_fetch storage_usage storage_page view home home_view
            image art_loader art_fetch sheet_view welcome welcome_view i18n
            text_input update_check theme game_menu keyboard_view
        )
        set(HARDRPG_LAUNCHER_SOURCES)
        foreach(_nl ${HARDRPG_LAUNCHER_NAMES})
            list(APPEND HARDRPG_LAUNCHER_SOURCES "${HARDRPG_SRC}/src/native_launcher/${_nl}.cpp")
        endforeach()
        add_library(hardrpg_menu STATIC
            src/vita_menu_layer.cpp
            ${HARDRPG_LAUNCHER_SOURCES}
            "${HARDRPG_SRC}/src/display/vita-stats.cpp"
            "${HARDRPG_SRC}/src/vita_pthread_once.c"
        )
        target_include_directories(hardrpg_menu PRIVATE
            ${CMAKE_SOURCE_DIR}/src
            ${VITASDK}/arm-vita-eabi/include
            "${HARDRPG_SRC}/src"
            "${HARDRPG_DEPS}/prefix/include"
            "${HARDRPG_DEPS}/prefix/include/freetype2"
            "${HARDRPG_DEPS}/prefix/include/SDL2"
        )
        target_compile_definitions(hardrpg_menu PRIVATE
            VITA HARDRPG_IN_GAME_MENU MKXPZ_PROTO_LAUNCHER MKXPZ_NATIVE_LAUNCHER
        )
        target_compile_options(hardrpg_menu PRIVATE -Os -w -Wno-psabi -fno-rtti -ffunction-sections -fdata-sections)
        target_compile_definitions(vita_runtime_vita.elf PRIVATE HARDRPG_IN_GAME_MENU)
        target_link_libraries(vita_runtime_vita.elf PRIVATE
            -Wl,--start-group
            hardrpg_menu
            "${HARDRPG_DEPS}/prefix/lib/libphysfs.a"
            "${HARDRPG_DEPS}/prefix/lib/libfreetype.a"
            "${HARDRPG_DEPS}/prefix/lib/libbz2.a"
            "${HARDRPG_DEPS}/prefix/lib/libiconv.a"
            "${HARDRPG_DEPS}/release-network/prefix/lib/libcurl.a"
            turbojpeg webp sharpyuv mbedtls mbedx509 mbedcrypto jpeg png z
            SceDisplay_stub SceAppMgr_stub SceAppUtil_stub SceIme_stub
            SceCommonDialog_stub ScePower_stub SceCtrl_stub SceTouch_stub
            SceNet_stub SceNetCtl_stub SceSysmodule_stub SceIofilemgr_stub
            SceRtc_stub SceKernelThreadMgr_stub
            -Wl,--end-group
        )
    endif()
    if(JS_ENGINE STREQUAL "V8")
        # The Vita V8 platform layer counts thread_local lookups through this
        # wrap, and needs the kernel stubs below.
        # --gc-sections as in the V8 test shell: V8 carries unused paths
        # (time zones, getrlimit) the Vita libc does not have.
        target_link_options(vita_runtime_vita.elf PRIVATE -Wl,--wrap=__emutls_get_address -Wl,--gc-sections)
        target_link_libraries(vita_runtime_vita.elf PRIVATE
            SceKernelThreadMgr_stub SceSysmem_stub SceProcessmgr_stub SceRtc_stub)
    endif()

    add_executable(vita_fbo_check.elf EXCLUDE_FROM_ALL tests/native/fbo_vita.cpp)
    target_include_directories(vita_fbo_check.elf PRIVATE
        ${CMAKE_SOURCE_DIR}/src ${VITASDK}/arm-vita-eabi/include)
    if(VITAGL_LOCAL)
        target_link_directories(vita_fbo_check.elf PRIVATE ${VITAGL_LOCAL})
    endif()
    target_link_directories(vita_fbo_check.elf PRIVATE ${VITASDK}/arm-vita-eabi/lib)
    get_target_property(VITA_RUNTIME_LIBRARIES vita_runtime_vita.elf LINK_LIBRARIES)
    target_link_libraries(vita_fbo_check.elf PRIVATE ${VITA_RUNTIME_LIBRARIES})
    target_compile_options(vita_fbo_check.elf PRIVATE -O2 -g)

    # VPK packaging: TITLE_ID + assets live in the game dir on ux0, so the
    # VPK only carries the binary, polyfills, and the MZ compat bundle.
    add_custom_target(vpk
        COMMAND ${CMAKE_COMMAND} -E make_directory ${CMAKE_BINARY_DIR}/vpk/sce_sys
        COMMAND ${VITASDK}/bin/vita-mksfoex
                -s TITLE_ID=${VITA_TITLE_ID} ${VITA_SFO_EXTRA}
                "${VITA_TITLE}"
                ${CMAKE_BINARY_DIR}/vpk/sce_sys/param.sfo
        COMMAND ${VITASDK}/bin/vita-elf-create $<TARGET_FILE:vita_runtime_vita.elf>
                ${CMAKE_BINARY_DIR}/vpk/vita_runtime.velf
        COMMAND ${VITASDK}/bin/vita-make-fself -na
                ${CMAKE_BINARY_DIR}/vpk/vita_runtime.velf
                ${CMAKE_BINARY_DIR}/vpk/eboot.bin
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
                ${CMAKE_SOURCE_DIR}/src/polyfills.js ${CMAKE_BINARY_DIR}/vpk/polyfills.js
        COMMAND ${VITASDK}/bin/vita-pack-vpk
                -s ${CMAKE_BINARY_DIR}/vpk/sce_sys/param.sfo
                -b ${CMAKE_BINARY_DIR}/vpk/eboot.bin
                -a ${CMAKE_BINARY_DIR}/vpk/polyfills.js=polyfills.js
                -a ${CMAKE_SOURCE_DIR}/src/rpg_update_helpers.js=rpg_update_helpers.js
                -a ${CMAKE_SOURCE_DIR}/src/playtest.js=playtest.js
                -a ${CMAKE_SOURCE_DIR}/src/profile_hooks.js=profile_hooks.js
                -a ${CMAKE_SOURCE_DIR}/src/mv_natives.js=mv_natives.js
                -a ${CMAKE_SOURCE_DIR}/src/mv_logic_fast.js=mv_logic_fast.js
                -a ${CMAKE_SOURCE_DIR}/src/mv_plugin_rewrites.js=mv_plugin_rewrites.js
                -a ${CMAKE_SOURCE_DIR}/src/mv_window_release.js=mv_window_release.js
                -a ${CMAKE_SOURCE_DIR}/src/mv_image_adopt.js=mv_image_adopt.js
                -a ${CMAKE_SOURCE_DIR}/src/pixi_walk_fast.js=pixi_walk_fast.js
                -a ${CMAKE_SOURCE_DIR}/src/pixi7_canvas.js=pixi7_canvas.js
                -a ${CMAKE_SOURCE_DIR}/src/cheats.js=cheats.js
                -a ${CMAKE_SOURCE_DIR}/src/mvmz_osk.js=mvmz_osk.js
                -a ${CMAKE_SOURCE_DIR}/src/crash_rescue_mvmz.js=crash_rescue_mvmz.js
                -a ${CMAKE_SOURCE_DIR}/src/mz/pixi-legacy-5.2.4.min.js=mz/pixi-legacy-5.2.4.min.js
                -a ${CMAKE_SOURCE_DIR}/src/mz/pixi-legacy-5.3.12.min.js=mz/pixi-legacy-5.3.12.min.js
                -a ${CMAKE_SOURCE_DIR}/src/mz/mz_adapter_early.js=mz/mz_adapter_early.js
                -a ${CMAKE_SOURCE_DIR}/src/mz/mz_file_store.js=mz/mz_file_store.js
                -a ${CMAKE_SOURCE_DIR}/src/mz/mz_adapter_late.js=mz/mz_adapter_late.js
                -a ${CMAKE_SOURCE_DIR}/src/mz/mz_canvas_screen.js=mz/mz_canvas_screen.js
                    -a ${CMAKE_SOURCE_DIR}/src/mz/mz_canvas_tiles.js=mz/mz_canvas_tiles.js
                -a ${CMAKE_SOURCE_DIR}/src/mz/mz_webaudio_stream.js=mz/mz_webaudio_stream.js
                -a ${CMAKE_SOURCE_DIR}/src/mz/mz_pattern_release.js=mz/mz_pattern_release.js
                -a ${CMAKE_SOURCE_DIR}/src/mz/mz_font_fallback.ttf=mz/mz_font_fallback.ttf
                -a ${CMAKE_SOURCE_DIR}/shaders/bin/present_v.gxp=shaders/present_v.gxp
                -a ${CMAKE_SOURCE_DIR}/shaders/bin/present_f.gxp=shaders/present_f.gxp
                -a ${CMAKE_SOURCE_DIR}/shaders/bin/present_sharp_f.gxp=shaders/present_sharp_f.gxp
                -a ${CMAKE_SOURCE_DIR}/shaders/bin/present_box_f.gxp=shaders/present_box_f.gxp
                -a ${CMAKE_SOURCE_DIR}/shaders/bin/canvas_v.gxp=shaders/canvas_v.gxp
                -a ${CMAKE_SOURCE_DIR}/shaders/bin/solid_f.gxp=shaders/solid_f.gxp
                -a ${CMAKE_SOURCE_DIR}/shaders/bin/texture_f.gxp=shaders/texture_f.gxp
                -a ${CMAKE_SOURCE_DIR}/shaders/bin/sprite_f.gxp=shaders/sprite_f.gxp
                -a ${CMAKE_SOURCE_DIR}/shaders/bin/text_f.gxp=shaders/text_f.gxp
                -a ${CMAKE_SOURCE_DIR}/shaders/bin/gradient_f.gxp=shaders/gradient_f.gxp
                -a ${CMAKE_SOURCE_DIR}/shaders/bin/tint_f.gxp=shaders/tint_f.gxp
                -a ${CMAKE_SOURCE_DIR}/shaders/bin/efk_v.gxp=shaders/efk_v.gxp
                -a ${CMAKE_SOURCE_DIR}/shaders/bin/efk_f.gxp=shaders/efk_f.gxp
                ${CMAKE_BINARY_DIR}/FearHunger.vpk
        DEPENDS vita_runtime_vita.elf
        COMMENT "Packaging FearHunger.vpk"
        VERBATIM
    )
endif()

target_compile_definitions(runtime PRIVATE FH_HARDWARE_BUILD)

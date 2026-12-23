physfs = dependency('physfs', version: '>=2.1', static: build_static)
openal = dependency('openal', static: build_static, method: 'pkg-config')
theora = dependency('theora', static: build_static)
vorbisfile = dependency('vorbisfile', static: build_static)
vorbis = dependency('vorbis', static: build_static)
ogg = dependency('ogg', static: build_static)
sdl2 = dependency('SDL2', static: build_static)
freetype = dependency('freetype2', static: build_static)
pixman = dependency('pixman-1', static: build_static)
png = dependency('libpng', static: build_static)
zlib = dependency('zlib', static: build_static)
uchardet = dependency('uchardet', static: build_static)

bz2 = compilers['cpp'].find_library('bz2', dirs: get_option('vita_libdir'), static: true)
iconv = compilers['cpp'].find_library('iconv', dirs: get_option('vita_libdir'), static: true)
global_dependencies += compilers['cpp'].find_library('charset', dirs: get_option('vita_libdir'), static: true)

# If OpenSSL is present, you get HTTPS support
if get_option('enable-https') == true
    openssl = dependency('openssl', required: false, static: build_static)
    if openssl.found() == true
        global_dependencies += openssl
        global_args += '-DMKXPZ_SSL'
    else
        warning('Could not locate OpenSSL. HTTPS will be disabled.')
    endif
endif

global_link_args += ['-static-libgcc', '-static-libstdc++']
global_args += '-DAL_LIBTYPE_STATIC'

alcdev_struct = 'ALCdevice_struct'
if openal.type_name() == 'pkgconfig'
    if openal.version().version_compare('>=1.20.1')
        alcdev_struct = 'ALCdevice'
    endif
endif

global_args += '-DMKXPZ_ALCDEVICE=' + alcdev_struct


global_include_dirs += include_directories('.',
    'audio',
    'crypto',
    'display', 'display/gl', 'display/libnsgif', 'display/libnsgif/utils',
    'etc',
    'filesystem', 'filesystem/ghc',
    'input',
    'net',
    'system',
    'util', 'util/sigslot', 'util/sigslot/adapter'
)

# SDL2 precedes OpenAL so real surface symbols win over legacy aliases.
global_dependencies += [sdl2, openal, zlib, bz2, pixman, physfs, theora, vorbisfile, vorbis, ogg, freetype, png, iconv, uchardet]
if host_system == 'vita'
    # SDL2's Vita backend presents the GLES entry points, while vitaGL owns
    # the actual SGX543/GXM context and swap chain.
    vita_libdir = [get_option('vita_libdir'), get_option('vita_sdk_libdir')]
    if get_option('vita_libdir') == '' or get_option('vita_sdk_libdir') == ''
        error('Vita dependency and SDK library directories must be supplied by scripts/build-vita.sh')
    endif
    global_sources += files('display/wmv-player.cpp')
    # libav's enums are 32 bits. Do not change the ABI of the SDK-facing code.
    decoder = static_library('wmv-decoder', 'display/wmv-decoder.cpp',
        cpp_args: ['-fno-short-enums', '-I' + get_option('vita_libdir') + '/../include'])
    global_dependencies += declare_dependency(link_with: decoder)
    foreach lib : ['avformat', 'avcodec', 'swresample', 'avutil']
        global_dependencies += compilers['cpp'].find_library(lib, dirs: get_option('vita_libdir'), static: true)
    endforeach
    global_args += '-DMKXPZ_VITA_FLUIDLITE'
    global_dependencies += compilers['cpp'].find_library('fluidlite', dirs: vita_libdir, static: true, required: true)
    vita_gl = compilers['cpp'].find_library('vitaGL', dirs: vita_libdir, static: true, required: true)
    vita_mathneon = compilers['cpp'].find_library('mathneon', dirs: vita_libdir, static: true, required: true)
    vita_appmgr = compilers['cpp'].find_library('SceAppMgr_stub', dirs: vita_libdir, static: true, required: true)
    vita_apputil = compilers['cpp'].find_library('SceAppUtil_stub', dirs: vita_libdir, static: true, required: true)
    vita_ctrl = compilers['cpp'].find_library('SceCtrl_stub', dirs: vita_libdir, static: true, required: true)
    vita_common_dialog = compilers['cpp'].find_library('SceCommonDialog_stub', dirs: vita_libdir, static: true, required: true)
    vita_dmac = compilers['cpp'].find_library('SceKernelDmacMgr_stub', dirs: vita_libdir, static: true, required: true)
    vita_modulemgr = compilers['cpp'].find_library('SceKernelModulemgr_stub', dirs: vita_libdir, static: true, required: true)
    vita_shacc = compilers['cpp'].find_library('SceShaccCg_stub', dirs: vita_libdir, static: true, required: true)
    vita_shark = compilers['cpp'].find_library('vitashark', dirs: vita_libdir, static: true, required: true)
    vita_threadmgr = compilers['cpp'].find_library('SceKernelThreadMgr_stub', dirs: vita_libdir, static: true, required: true)
    global_dependencies += [vita_gl, vita_mathneon, vita_appmgr, vita_apputil, vita_ctrl, vita_common_dialog, vita_dmac, vita_modulemgr, vita_shacc, vita_shark, vita_threadmgr]
    global_dependencies += compilers['cpp'].find_library('SceTouch_stub', dirs: vita_libdir, static: true, required: true)
    # sceAvPlayer: hardware MP4 playback for RPGXPVideoDecoder.dll games.
    foreach lib : ['SceAvPlayer_stub', 'SceSysmodule_stub']
        global_dependencies += compilers['cpp'].find_library(lib, dirs: vita_libdir, static: true, required: true)
    endforeach
    if get_option('proto_launcher')
        global_dependencies += compilers['cpp'].find_library('curl', dirs: get_option('vita_network_libdir'), static: true, required: true)
        foreach lib : ['turbojpeg', 'webp', 'sharpyuv', 'mbedtls', 'mbedx509', 'mbedcrypto', 'SceNet_stub', 'SceNetCtl_stub', 'SceRtc_stub', 'ScePower_stub']
            global_dependencies += compilers['cpp'].find_library(lib, dirs: vita_libdir, static: true, required: true)
        endforeach
        global_link_args += '-Wl,--wrap=sceCommonDialogUpdate'
        global_dependencies += [
            compilers['cpp'].find_library('SceIme_stub', dirs: vita_libdir, static: true, required: true),
            compilers['cpp'].find_library('SceSysmodule_stub', dirs: vita_libdir, static: true, required: true),
        ]
    endif

    # SDL keeps its vitaGL references weak so no-GL SDL clients can link
    # without the renderer. Make the production executable pull the real
    # renderer and its lifecycle entry points into the static image.
    global_link_args += ['-Wl,-u,vglInit', '-Wl,-u,vglSwapBuffers', '-Wl,-u,vglGetProcAddress']
endif

if get_option('shared_fluid') == true
    fluidsynth = dependency('fluidsynth', static: build_static)
    add_project_arguments('-DSHARED_FLUID', language: 'cpp')
    global_dependencies += fluidsynth
endif

if get_option('cjk_fallback_font') == true
    add_project_arguments('-DMKXPZ_CJK_FONT', language: 'cpp')
endif

main_source = files(
    'main.cpp',
    'config.cpp',
    'eventthread.cpp',
    'settingsmenu.cpp',
    'sharedstate.cpp',

    'audio/alstream.cpp',
    'audio/audio.cpp',
    'audio/audiostream.cpp',
    'audio/fluid-fun.cpp',
    'audio/midisource.cpp',
    'audio/sdlsoundsource.cpp',
    'audio/soundemitter.cpp',
    'audio/vorbissource.cpp',
    'theoraplay/theoraplay.c',

    'crypto/rgssad.cpp',

    'display/autotiles.cpp',
    'display/autotilesvx.cpp',
    'display/bitmap.cpp',
    'display/font.cpp',
    'display/graphics.cpp',
    'display/plane.cpp',
    'display/sprite.cpp',
    'display/tilemap.cpp',
    'display/tilemapvx.cpp',
    'display/viewport.cpp',
    'display/window.cpp',
    'display/windowvx.cpp',

    'display/libnsgif/libnsgif.c',
    'display/libnsgif/lzw.c',

    'display/gl/gl-debug.cpp',
    'display/gl/gl-fun.cpp',
    'display/gl/gl-meta.cpp',
    'display/gl/glstate.cpp',
    'display/gl/scene.cpp',
    'display/gl/shader.cpp',
    'display/gl/shader-warmup.cpp',
    'display/gl/texpool.cpp',
    'display/gl/tileatlas.cpp',
    'display/gl/tileatlasvx.cpp',
    'display/gl/tilequad.cpp',
    'display/gl/vertex.cpp',

    'util/iniconfig.cpp',
    'util/win-consoleutils.cpp',

    'etc/etc.cpp',
    'etc/table.cpp',

    'filesystem/filesystem.cpp',
    'filesystem/filesystemImpl.cpp',

    'input/input.cpp',
    'input/keybindings.cpp',

    'net/LUrlParser.cpp',
    'net/net.cpp',

    'system/systemImpl.cpp'
)

if host_system == 'vita'
    main_source += files('vita_video_decoder.cpp')
    main_source += files('vita_stubs.cpp', 'vita_posix_compat.c', 'vita_pthread_once.c', 'vita_livearea.cpp', 'input/vita_input.cpp', 'vita_error_report.cpp', 'vita_exit_guard.cpp', 'vita_resume.cpp', 'vita_runtime_log.c', 'vita_file_writes.c', 'vita_stat_cache.c', 'vita_boot_pack.c', 'asset_prefetch.cpp')
    global_link_args += '-Wl,--wrap=_write_r'
    global_link_args += ['-Wl,--wrap=malloc', '-Wl,--wrap=calloc', '-Wl,--wrap=realloc', '-Wl,--wrap=memalign', '-Wl,--wrap=free', '-Wl,--wrap=malloc_usable_size']
    global_link_args += '-Wl,--wrap=select'
    # Every process exit (exit, abort, Ruby exit!) goes through _exit; see vita_exit_guard.cpp.
    global_link_args += '-Wl,--wrap=_exit'
    # File writes, counted so cached folder listings know when to refresh.
    global_link_args += ['-Wl,--wrap=_open_r', '-Wl,--wrap=_rename_r', '-Wl,--wrap=_mkdir_r']
    # stat answered from folder listings held in memory (vita_stat_cache.c).
    global_link_args += ['-Wl,--wrap=_stat_r', '-Wl,--wrap=_close_r', '-Wl,--wrap=_unlink_r', '-Wl,--wrap=rmdir',
                         '-Wl,--wrap=utimes', '-Wl,--wrap=opendir', '-Wl,--wrap=readdir', '-Wl,--wrap=closedir']
    # Boot pack reads (vita_boot_pack.c).
    global_link_args += ['-Wl,--wrap=_read_r', '-Wl,--wrap=_lseek_r', '-Wl,--wrap=_fstat_r']
    # libstdc++ decides whether threads exist by the address of
    # pthread_cancel, which nothing else links in. Without it std::mutex
    # never locks and shared_ptr and locale counts are not atomic, so the
    # launcher's audio, artwork and library threads raced (heap corruption).
    global_link_args += '-Wl,-u,pthread_cancel'
    if get_option('proto_launcher')
        main_source += files('vita_proto_launcher.cpp')
        global_args += '-DMKXPZ_PROTO_LAUNCHER'
        main_source += files('native_launcher/model.cpp', 'native_launcher/ui.cpp', 'native_launcher/save_backups.cpp', 'native_launcher/achievements.cpp', 'native_launcher/achievement_fetch.cpp', 'native_launcher/storage_usage.cpp', 'native_launcher/storage_page.cpp', 'native_launcher/view.cpp', 'native_launcher/home.cpp', 'native_launcher/home_view.cpp', 'native_launcher/image.cpp', 'native_launcher/art_loader.cpp', 'native_launcher/art_fetch.cpp', 'native_launcher/sheet_view.cpp', 'native_launcher/welcome.cpp', 'native_launcher/welcome_view.cpp', 'native_launcher/i18n.cpp', 'native_launcher/runtime.cpp', 'native_launcher/text_input.cpp', 'native_launcher/update_check.cpp', 'native_launcher/theme.cpp', 'native_launcher/launcher_audio.cpp', 'native_launcher/game_menu.cpp', 'native_launcher/keyboard_view.cpp', 'display/vita-stats.cpp')
        global_args += '-DMKXPZ_NATIVE_LAUNCHER'
    endif
    if get_option('vita_diagnostics')
        main_source += files('vita_diagnostic.cpp', 'vita_uid_auditor_bridge.c')
        global_link_args += [
            '-Wl,-Map,mkxp-z.map',
            '-Wl,--wrap=sceKernelCreateSema', '-Wl,--wrap=sceKernelDeleteSema',
            '-Wl,--wrap=sceKernelCreateMutex', '-Wl,--wrap=sceKernelDeleteMutex',
            '-Wl,--wrap=sceKernelCreateThread', '-Wl,--wrap=sceKernelDeleteThread',
            '-Wl,--wrap=sceKernelCreateLwMutex', '-Wl,--wrap=sceKernelDeleteLwMutex',
            '-Wl,--wrap=sceKernelCreateEventFlag', '-Wl,--wrap=sceKernelDeleteEventFlag',
            '-Wl,--wrap=sceKernelCreateMsgPipe', '-Wl,--wrap=sceKernelDeleteMsgPipe',
            '-Wl,--wrap=sceKernelAllocMemBlock', '-Wl,--wrap=sceKernelFreeMemBlock',
            '-Wl,--wrap=sem_init', '-Wl,--wrap=sem_destroy',
            '-Wl,--wrap=pthread_mutex_init', '-Wl,--wrap=pthread_mutex_destroy',
            '-Wl,--wrap=pthread_cond_init', '-Wl,--wrap=pthread_cond_destroy',
        ]
    endif
    global_args += ['-D_GNU_SOURCE=1']
endif

global_sources += main_source

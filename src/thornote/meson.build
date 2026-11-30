if target_platform == 'emscripten'
  cmake = import('cmake')
  sdl_options = cmake.subproject_options()
  sdl_options.add_cmake_defines({
    'SDL_SHARED': false,
    'SDL_STATIC': true,
    'SDL_INSTALL': false,
    'SDL_TEST_LIBRARY': false,
    'SDL_TESTS': false,
    'SDL_AUDIO': false,
    'SDL_VIDEO': true,
    'SDL_GPU': false,
    'SDL_RENDER': false,
    'SDL_CAMERA': false,
    'SDL_JOYSTICK': false,
    'SDL_HAPTIC': false,
    'SDL_HIDAPI': false,
    'SDL_SENSOR': false,
    'SDL_OPENGL': false,
    'SDL_OPENGLES': render_engine == 'gl',
    'SDL_PTHREADS': false,
    'CMAKE_C_FLAGS_RELEASE': '-Os -DNDEBUG',
  })
  sdl_options.set_install(false)
  sdl_options.set_override_option('warning_level', '0')
  sdl = cmake.subproject('sdl3', options: sdl_options)
  sdl_dep = sdl.dependency('SDL3-static')
else
  sdl_dep = dependency('sdl3', version: '>=3.2.0')
endif
app_id = 'org.thorvg.ThorNote'
app_icon = meson.project_source_root() / 'resource/icon.svg'
identity_data = configuration_data()
identity_data.set('THORNOTE_APP_ID', app_id)
identity_data.set('THORNOTE_APP_VERSION', meson.project_version())
identity_data.set('THORNOTE_ICON_SVG', import('fs').read(app_icon))
identity_data.set('THORVG_SYMBOL_SVG', import('fs').read(meson.project_source_root() / 'resource/brand/thorvg-symbol.svg'))

thornote_sources = files('path.h')
thornote_deps = [ui_dep, storage_dep, sdl_dep]
thornote_data = get_option('datadir') / 'thornote'
thornote_name = 'ThorNote'
thornote_args = [
  '-DTHORNOTE_SOURCE_DATA="' + meson.current_source_dir() / 'data' + '"',
  '-DTHORNOTE_INSTALL_DATA="' + get_option('prefix') / thornote_data + '"',
]
if threads
  thornote_args += '-DTHORNOTE_THREADS'
endif
thornote_link_args = []
thornote_link_depends = []
subdir('app')
subdir('documents')
subdir('preferences')
subdir('scripting')
subdir('extensions')
subdir('widgets')
subdir('platform')
subdir('shell')

thornote_app = static_library(
  'thornote-app',
  thornote_sources,
  include_directories: src_inc,
  dependencies: thornote_deps,
  cpp_args: thornote_args,
  objcpp_args: ['-std=c++20', '-fobjc-arc'],
)
thornote_app_dep = declare_dependency(
  link_with: thornote_app,
  include_directories: src_inc,
  dependencies: thornote_deps,
  compile_args: thornote_args,
)

thornote_runtime_paths = []
foreach runtime_dep: [thorvg_dep, sdl_dep, lua_dep]
  runtime_path = runtime_dep.get_variable(pkgconfig: 'libdir', default_value: '')
  if runtime_path != '' and runtime_path not in thornote_runtime_paths
    thornote_runtime_paths += runtime_path
  endif
endforeach

if target_platform == 'emscripten'
  configure_file(input: 'platform/emscripten/recovery_worker.js', output: 'ThorNote.recovery.js', copy: true)
  thornote_link_args += [
    '-sALLOW_MEMORY_GROWTH=1',
    '-sMAXIMUM_MEMORY=4GB',
    '-sSTACK_SIZE=1048576',
    '-sENVIRONMENT=web',
    '-sEXPORTED_RUNTIME_METHODS=FS,IDBFS,ENV,addRunDependency,removeRunDependency',
    '-lidbfs.js',
    '--embed-file', meson.current_source_dir() / 'data/layouts@/layouts',
    '--embed-file', meson.current_source_dir() / 'data/themes@/themes',
  ]
  if render_engine == 'gl'
    thornote_link_args += ['-sMIN_WEBGL_VERSION=2', '-sMAX_WEBGL_VERSION=2']
  endif
  if threads
    # Shared memory needs a cross-origin isolated page, so the page loads this build there and ThorNote.js elsewhere.
    thornote_name = 'ThorNote.threads'
    # A thread started later waits for the page to yield, so every thread starts with the page:
    # one per core but one for ThorVG and up to four task workers.
    thornote_link_args += '-sPTHREAD_POOL_SIZE=navigator.hardwareConcurrency+3'
    # Growth with threads slows heap access from JavaScript; this build accepts that to keep the heap growable.
    thornote_link_args += '-Wno-pthreads-mem-growth'
  endif
  thornote_link_depends += files('data/layouts/titlebar.lua', 'data/layouts/workspace.lua')
  thornote_link_depends += files('data/themes/light.lua', 'data/themes/dark.lua')
  # The optimization level also selects the optimized runtime and the post-link passes.
  if get_option('optimization') in ['1', '2', '3', 's']
    thornote_link_args += '-O' + get_option('optimization')
  endif
  if get_option('optimization') == 's'
    thornote_link_args += '-sBINARYEN_EXTRA_PASSES=gufa-optimizing,merge-similar-functions,--converge'
  endif
endif

thornote_main = files('main.cpp')
thornote = executable(
  thornote_name,
  thornote_main,
  dependencies: thornote_app_dep,
  link_args: thornote_link_args,
  link_depends: thornote_link_depends,
  install: true,
  install_rpath: ':'.join(thornote_runtime_paths),
)
thornote_fonts = files(
  'data/assets/Pretendard-Regular.ttf',
  'data/assets/Pretendard-Bold.ttf',
  'data/assets/Pretendard.LICENSE',
  'data/assets/DejaVuSansMono.ttf',
  'data/assets/DejaVuSans.LICENSE',
  'data/assets/AnimatedEmoji.LICENSE',
)
thornote_layouts = files('data/layouts/workspace.lua', 'data/layouts/titlebar.lua')
install_data(thornote_fonts, install_dir: thornote_data / 'assets', install_tag: 'runtime')
install_data(thornote_layouts, install_dir: thornote_data / 'layouts', install_tag: 'runtime')
install_symlink(
  'tnote',
  pointing_to: 'ThorNote',
  install_dir: get_option('bindir'),
)

if target_platform == 'macos'
  subdir('platform/macos/bundle')
endif

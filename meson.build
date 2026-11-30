project(
  'ThorNote',
  'cpp',
  version: '0',
  meson_version: '>=1.2',
  default_options: [
    'buildtype=debugoptimized',
    'werror=false',
    'optimization=3',
    'cpp_std=c++20',
    'warning_level=2',
    'default_library=static',
  ],
)

target_platform = host_machine.system()
if target_platform == 'darwin'
  target_platform = 'macos'
endif
# 'cpu' rasterizes with partial rendering; 'gl' draws with OpenGL or WebGL 2.
render_engine = 'cpu'
threads = get_option('threads')

src_inc = include_directories('src')
if target_platform == 'emscripten'
  if threads
    # Shared memory requires every object to be built for threads, the subprojects included.
    add_global_arguments('-pthread', language: ['c', 'cpp'])
    add_global_link_arguments('-pthread', language: ['c', 'cpp'])
  endif
  # WebAssembly has no system packages; ThorVG comes from its wrap.
  thorvg = subproject(
    'thorvg',
    default_options: [
      'buildtype=' + get_option('buildtype'),
      'optimization=' + get_option('optimization'),
      'b_ndebug=' + get_option('b_ndebug'),
      'engines=' + render_engine,
      'loaders=svg,lottie,ttf,png,jpg,webp,gif',
      'threads=' + threads.to_string(),
      'extra=',
      'static=true',
      'warning_level=0',
    ],
  )
  # The module headers are installed with ThorVG but missing from its subproject dependency.
  thorvg_dep = declare_dependency(
    dependencies: thorvg.get_variable('thorvg_dep'),
    include_directories: thorvg.get_variable('headers'),
  )
else
  thorvg_dep = dependency('thorvg-1', version: '>=1.2.0')
endif
if target_platform == 'macos'
  # Shared dependencies and the C++ runtime reach a link line twice, which the linker would report on every link.
  add_project_link_arguments(
    meson.get_compiler('cpp').get_supported_link_arguments('-Wl,-no_warn_duplicate_libraries'),
    language: ['cpp', 'objcpp'],
  )
endif
subdir('src')
if target_platform != 'emscripten'
  subdir('tests')
endif

clang_tidy = find_program('clang-tidy', native: true, version: '>=19', required: false)
run_clang_tidy = find_program('run-clang-tidy', 'run-clang-tidy.py', native: true, required: false)
if clang_tidy.found() and run_clang_tidy.found()
  tidy_command = [run_clang_tidy]
  if target_platform == 'macos' and not meson.is_cross_build()
    tidy_command = [find_program('xcrun', native: true), run_clang_tidy.full_path()]
  endif

  run_target('clang-tidy', command: [
    find_program('python3', native: true),
    files('tools/run_clang_tidy.py'),
    meson.project_source_root(),
  ] + tidy_command + [
    '-clang-tidy-binary', clang_tidy.full_path(),
    '-p', meson.project_build_root(),
    '-quiet',
  ])
endif

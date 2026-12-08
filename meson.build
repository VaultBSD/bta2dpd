project('bta2dpd', 'c',
  version: '0.1.4',
  license: 'BSD-2-Clause',
  default_options: [
    'c_std=c11',
    'warning_level=2',
    'werror=true',
  ],
)

cc = meson.get_compiler('c')
is_freebsd = host_machine.system() == 'freebsd'

if not is_freebsd
  add_project_arguments('-D_POSIX_C_SOURCE=200809L', language: 'c')
endif

if is_freebsd
  add_project_arguments(['-isystem', '/usr/local/include'], language: 'c')
endif

strict_cflags = cc.get_supported_arguments([
  '-Wpedantic',
  '-Wshadow',
  '-Wconversion',
  '-Wformat=2',
  '-fno-common',
  '-fstack-protector-strong',
])
add_project_arguments(strict_cflags, language: 'c')

hardened_ldflags = cc.get_supported_link_arguments([
  '-Wl,-z,relro',
  '-Wl,-z,now',
])
add_project_link_arguments(hardened_ldflags, language: 'c')

if get_option('coverage')
  cov_flags = ['-fprofile-instr-generate', '-fcoverage-mapping']
  add_project_arguments(cov_flags, language: 'c')
  add_project_link_arguments(cov_flags, language: 'c')
endif

msan_mode = get_option('msan')
if msan_mode
  msan_flags = [
    '-fsanitize=memory',
    '-fsanitize-memory-track-origins=2',
    '-fno-omit-frame-pointer',
  ]
  add_project_arguments(msan_flags, language: 'c')
  add_project_link_arguments(msan_flags, language: 'c')
endif

threads_dep = dependency('threads')
m_dep = cc.find_library('m', required: false)

core_inc = include_directories('src')

bta2dpd_core_lib = static_library('bta2dpd_core',
  [
    'src/avdtp_proto.c',
    'src/avrcp_proto.c',
    'src/config.c',
    'src/ring.c',
  ],
  include_directories: core_inc,
  dependencies: [m_dep],
)

bta2dpd_core_dep = declare_dependency(
  link_with: bta2dpd_core_lib,
  include_directories: core_inc,
  dependencies: [m_dep],
)

if not msan_mode
  avcodec_dep = dependency('libavcodec', required: false, include_type: 'system')
  avutil_dep = dependency('libavutil', required: false, include_type: 'system')
  if not avcodec_dep.found()
    avcodec_dep = cc.find_library('avcodec', dirs: ['/usr/local/lib'])
  endif
  if not avutil_dep.found()
    avutil_dep = cc.find_library('avutil', dirs: ['/usr/local/lib'])
  endif

  engine_deps = [bta2dpd_core_dep, avcodec_dep, avutil_dep, threads_dep, m_dep]
  if is_freebsd
    bt_dep = cc.find_library('bluetooth')
    cuse_dep = cc.find_library('cuse')
    engine_deps += [cuse_dep]
  endif

  bta2dpd_engine_lib = static_library('bta2dpd_engine',
    [
      'src/a2dp_codec.c',
      'src/audio_cuse.c',
      'src/avdtp_session.c',
    ],
    include_directories: core_inc,
    dependencies: engine_deps,
  )

  bta2dpd_engine_dep = declare_dependency(
    link_with: bta2dpd_engine_lib,
    include_directories: core_inc,
    dependencies: engine_deps,
  )

  if is_freebsd
    executable('bta2dpd',
      [
        'src/main.c',
        'src/l2cap_freebsd.c',
      ],
      dependencies: [bta2dpd_engine_dep, bt_dep],
      install: true,
      install_dir: get_option('sbindir'),
    )
    install_man('man/bta2dpd.8')
  endif
endif

if get_option('tests')
  test_msan_core = executable('test_msan_core',
    [
      'tests/test_avdtp_proto.c',
      'tests/test_avrcp_proto.c',
      'tests/test_ring_config.c',
      'tests/test_msan_main.c',
    ],
    dependencies: [bta2dpd_core_dep],
  )
  test('msan_core', test_msan_core, suite: 'unit')

  if not msan_mode
    test_proto = executable('test_avdtp_proto',
      ['tests/test_avdtp_proto.c'],
      c_args: ['-DBTA2DPD_TEST_STANDALONE'],
      dependencies: [bta2dpd_core_dep],
    )
    test('avdtp_proto', test_proto, suite: 'unit')

    test_avrcp = executable('test_avrcp_proto',
      ['tests/test_avrcp_proto.c'],
      c_args: ['-DBTA2DPD_TEST_STANDALONE'],
      dependencies: [bta2dpd_core_dep],
    )
    test('avrcp_proto', test_avrcp, suite: 'unit')

    test_rc = executable('test_ring_config',
      ['tests/test_ring_config.c'],
      c_args: ['-DBTA2DPD_TEST_STANDALONE'],
      dependencies: [bta2dpd_core_dep],
    )
    test('ring_config', test_rc, suite: 'unit')

    test_codec = executable('test_a2dp_codec',
      ['tests/test_a2dp_codec.c'],
      dependencies: [bta2dpd_engine_dep],
    )
    test('a2dp_codec', test_codec, suite: 'codec')

    test_e2e = executable('test_session_e2e',
      ['tests/test_session_e2e.c'],
      dependencies: [bta2dpd_engine_dep],
    )
    test('session_e2e', test_e2e, suite: 'e2e', timeout: 30)

    test_th = executable('test_threading',
      ['tests/test_threading.c'],
      dependencies: [bta2dpd_engine_dep],
    )
    test('threading', test_th, suite: 'threading', timeout: 30)
  endif
endif

if get_option('fuzz') and not msan_mode
  fuzz_flags = ['-fsanitize=fuzzer,address,undefined', '-fno-omit-frame-pointer']
  executable('fuzz_avdtp',
    ['tests/fuzz_avdtp.c'],
    c_args: fuzz_flags,
    link_args: fuzz_flags,
    dependencies: [bta2dpd_core_dep],
  )
endif

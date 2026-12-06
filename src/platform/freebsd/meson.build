# FreeBSD platform build integration, backend sources, dependencies, and tests.
# Kept self-contained here so root meson.build only needs a single subdir() hook.

freebsd_platform_deps = []
freebsd_platform_sources = files(
  'charge_limit_section.cpp',
  'freebsd_accounts_impl.cpp',
  'freebsd_backlight_backend.cpp',
  'freebsd_bt_audio_router.cpp',
  'freebsd_network_factory.cpp',
  'freebsd_network_service.cpp',
  'freebsd_oss_audio_impl.cpp',
  'freebsd_oss_sound_output.cpp',
  'freebsd_power_dim_overlay.cpp',
  'freebsd_power_profiles_impl.cpp',
  'freebsd_session_power.cpp',
)
freebsd_platform_tests = [
  'freebsd_backlight',
  'freebsd_bt_audio_router',
  'freebsd_network',
  'freebsd_oss_audio',
  'freebsd_power_dim_overlay',
  'freebsd_session_power',
  'platform_service',
]

if host_machine.system() == 'freebsd'
  # Base clang does not search LOCALBASE (/usr/local/include) by default.
  # Use -idirafter so base system headers (e.g. native FreeBSD 15 <sys/inotify.h>)
  # retain priority over port shims like devel/libinotify.
  add_project_arguments('-idirafter', '/usr/local/include', language: ['c', 'cpp'])
  add_project_link_arguments('-L/usr/local/lib', language: ['c', 'cpp'])

  # FreeBSD's libtomlplusplus.so does not export toml::v3::ex::parse_error RTTI,
  # causing catch (const toml::parse_error&) across the DSO boundary to terminate.
  tomlplusplus_dep = declare_dependency(
    dependencies: [tomlplusplus_dep.partial_dependency(includes: true)],
    compile_args: ['-DTOML_HEADER_ONLY=1'],
  )

  freebsd_platform_deps += [
    cpp.find_library('80211', required: true),
    cpp.find_library('mixer', required: true),
  ]
  freebsd_platform_sources += files(
    'freebsd_system_probes.cpp',
  )
endif

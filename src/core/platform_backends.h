#pragma once

// Compile-time platform backend and capability selection macros.
//
// Linux builds default to the upstream D-Bus / sysfs implementations.
// FreeBSD builds default to native FreeBSD implementations (where implemented)
// or compile-time stubs (where FreeBSD backend work is still pending).
//
// Any individual backend or probe flag can be overridden at compile time with:
//   -DNOCTALIA_<SERVICE>_IMPL=<TypeName>
//   -DNOCTALIA_HAS_<CAPABILITY>=0|1

#ifdef __FreeBSD__

#ifndef NOCTALIA_NETWORK_FACTORY_IMPL
#define NOCTALIA_NETWORK_FACTORY_IMPL FreebsdNetworkFactoryImpl
#endif

#ifndef NOCTALIA_BLUETOOTH_IMPL
#define NOCTALIA_BLUETOOTH_IMPL FreebsdBluetoothStubImpl
#endif

#ifndef NOCTALIA_POWER_PROFILES_IMPL
#define NOCTALIA_POWER_PROFILES_IMPL FreebsdPowerProfilesImpl
#endif

#ifndef NOCTALIA_LOGIND_IMPL
#define NOCTALIA_LOGIND_IMPL FreebsdLogindStubImpl
#endif

#ifndef NOCTALIA_ACCOUNTS_IMPL
#define NOCTALIA_ACCOUNTS_IMPL FreebsdAccountsImpl
#endif

#ifndef NOCTALIA_MODEM_IMPL
#define NOCTALIA_MODEM_IMPL FreebsdModemStubImpl
#endif

#ifndef NOCTALIA_BACKLIGHT_BACKEND_IMPL
#define NOCTALIA_BACKLIGHT_BACKEND_IMPL FreebsdBacklightBackendImpl
#endif

#ifndef NOCTALIA_AUDIO_SERVICE_IMPL
#define NOCTALIA_AUDIO_SERVICE_IMPL FreebsdOssAudioImpl
#endif

#ifndef NOCTALIA_SOUND_OUTPUT_IMPL
#define NOCTALIA_SOUND_OUTPUT_IMPL FreebsdOssSoundOutputImpl
#endif

#ifndef NOCTALIA_HAS_LOGIND
#define NOCTALIA_HAS_LOGIND 0
#endif

#ifndef NOCTALIA_HAS_FPRINTD
#define NOCTALIA_HAS_FPRINTD 0
#endif

#ifndef NOCTALIA_HAS_SYSFS_BACKLIGHT
#define NOCTALIA_HAS_SYSFS_BACKLIGHT 0
#endif

#ifndef NOCTALIA_HAS_SYSFS_LEDS
#define NOCTALIA_HAS_SYSFS_LEDS 0
#endif

#ifndef NOCTALIA_HAS_V4L2_CAMERA
#define NOCTALIA_HAS_V4L2_CAMERA 0
#endif

#ifndef NOCTALIA_HAS_GPU_TELEMETRY
#define NOCTALIA_HAS_GPU_TELEMETRY 0
#endif

#else // !__FreeBSD__

#ifndef NOCTALIA_NETWORK_FACTORY_IMPL
#define NOCTALIA_NETWORK_FACTORY_IMPL LinuxNetworkFactoryImpl
#endif

#ifndef NOCTALIA_BLUETOOTH_IMPL
#define NOCTALIA_BLUETOOTH_IMPL BluezBluetoothImpl
#endif

#ifndef NOCTALIA_POWER_PROFILES_IMPL
#define NOCTALIA_POWER_PROFILES_IMPL UpowerPowerProfilesImpl
#endif

#ifndef NOCTALIA_LOGIND_IMPL
#define NOCTALIA_LOGIND_IMPL SystemdLogindImpl
#endif

#ifndef NOCTALIA_ACCOUNTS_IMPL
#define NOCTALIA_ACCOUNTS_IMPL FreedesktopAccountsImpl
#endif

#ifndef NOCTALIA_MODEM_IMPL
#define NOCTALIA_MODEM_IMPL ModemManagerImpl
#endif

#ifndef NOCTALIA_BACKLIGHT_BACKEND_IMPL
#define NOCTALIA_BACKLIGHT_BACKEND_IMPL LinuxSysfsBacklightBackendImpl
#endif

#ifndef NOCTALIA_AUDIO_SERVICE_IMPL
#define NOCTALIA_AUDIO_SERVICE_IMPL PipeWireAudioImpl
#endif

#ifndef NOCTALIA_SOUND_OUTPUT_IMPL
#define NOCTALIA_SOUND_OUTPUT_IMPL PipeWireSoundOutputImpl
#endif

#ifndef NOCTALIA_HAS_LOGIND
#define NOCTALIA_HAS_LOGIND 1
#endif

#ifndef NOCTALIA_HAS_FPRINTD
#define NOCTALIA_HAS_FPRINTD 1
#endif

#ifndef NOCTALIA_HAS_SYSFS_BACKLIGHT
#define NOCTALIA_HAS_SYSFS_BACKLIGHT 1
#endif

#ifndef NOCTALIA_HAS_SYSFS_LEDS
#define NOCTALIA_HAS_SYSFS_LEDS 1
#endif

#ifndef NOCTALIA_HAS_V4L2_CAMERA
#define NOCTALIA_HAS_V4L2_CAMERA 1
#endif

#ifndef NOCTALIA_HAS_GPU_TELEMETRY
#define NOCTALIA_HAS_GPU_TELEMETRY 1
#endif

#endif // __FreeBSD__

namespace noctalia::platform {

  inline constexpr bool kHasLogind = NOCTALIA_HAS_LOGIND != 0;
  inline constexpr bool kHasFprintd = NOCTALIA_HAS_FPRINTD != 0;
  inline constexpr bool kHasSysfsBacklight = NOCTALIA_HAS_SYSFS_BACKLIGHT != 0;
  inline constexpr bool kHasSysfsLeds = NOCTALIA_HAS_SYSFS_LEDS != 0;
  inline constexpr bool kHasV4l2Camera = NOCTALIA_HAS_V4L2_CAMERA != 0;
  inline constexpr bool kHasGpuTelemetry = NOCTALIA_HAS_GPU_TELEMETRY != 0;

} // namespace noctalia::platform

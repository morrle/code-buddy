#ifndef NOTE4_VERSION_H_
#define NOTE4_VERSION_H_

// Single source of truth: injected from repository root `VERSION` via CMake
// (`firmware/CMakeLists.txt` -> `PROJECT_VER` -> `note4_config` compile defs).
#ifndef NOTE4_APP_VERSION
#define NOTE4_APP_VERSION "0.0.0-dev"
#endif

#ifndef NOTE4_APP_VERSION_TAG
#define NOTE4_APP_VERSION_TAG "v" NOTE4_APP_VERSION
#endif

// Semantic version without leading 'v', e.g. "0.5.1"
inline constexpr char kNote4AppVersion[] = NOTE4_APP_VERSION;

// Display version with leading 'v', e.g. "v0.5.1"
inline constexpr char kNote4FirmwareVersion[] = NOTE4_APP_VERSION_TAG;

#endif  // NOTE4_VERSION_H_

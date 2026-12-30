#pragma once

// Shared by the C++ protocol, the in-game label and Windows file properties.
#define MGMP_NET_PROTOCOL 57
#define MGMP_RELEASE_REVISION 1
#define MGMP_BUILD_LABEL "P57-R1"
#define MGMP_FILE_VERSION 0,MGMP_NET_PROTOCOL,MGMP_RELEASE_REVISION,0
#define MGMP_FILE_VERSION_STRING "0.57.1.0"
#ifndef RC_INVOKED
namespace mgmp {
inline constexpr char kBuildLabel[] = MGMP_BUILD_LABEL;
}
#endif

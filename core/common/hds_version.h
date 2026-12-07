// HarissaDS - (from HarissaCube / Harissa64 V2) version string, from the VERSION file at the repository
// root (passed by every build as HDS_VERSION).
#ifndef HDS_VERSION_H
#define HDS_VERSION_H

#define HDS_STRINGIFY2(x) #x
#define HDS_STRINGIFY(x) HDS_STRINGIFY2(x)

#ifdef HDS_VERSION
#define HDS_VERSION_STRING HDS_STRINGIFY(HDS_VERSION)
#else
#define HDS_VERSION_STRING "unknown"
#endif

#endif

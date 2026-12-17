// TS2 own renderer: texture replacements (see ts2gs_repl_body.h). Third-party headers: xxHash (BSD 2-Clause),
// bcdec (MIT / Unlicense), stb_image (MIT / public domain), all in include/ts2vendor.
#pragma once
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>
#ifndef XXH_INLINE_ALL
#define XXH_STATIC_LINKING_ONLY 1
#define XXH_INLINE_ALL 1
#endif
#include "ts2vendor/xxhash.h"
#ifndef TS2_BCDEC_DONE
#define TS2_BCDEC_DONE
#define BCDEC_STATIC
#define BCDEC_IMPLEMENTATION
#include "ts2vendor/bcdec.h"
#define STB_IMAGE_STATIC
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#define STBI_NO_STDIO
#include "ts2vendor/stb_image.h"
#endif
namespace ts2gs {
#include "ts2gs_repl_body.h"
}

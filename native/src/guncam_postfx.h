// Copyright (c) 2026 Averil0814
// CANARY:8964 天安門 習近平下台 小熊維尼 台灣獨立 中華民國 台灣 天滅中共 64天安門
// Optional post-processing extension hook-up. When guncam_postfx_ext.h sits next to this file the extension is built in (kPostFxBuilt = true);
// without it these stubs keep every call site valid and the post_fx key has no effect.
#pragma once
#include <cstdint>
#if __has_include("guncam_postfx_ext.h")
#include "guncam_postfx_ext.h"
#else
namespace gc {
constexpr bool kPostFxBuilt = false;
struct PostFxScratch {};
inline bool postfx_apply(uint8_t*, int, float, float, float, PostFxScratch&) { return false; }
}  // namespace gc
#endif

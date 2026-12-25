#pragma once
/* 0.25.0: heavy work runs on its own Express++ worker pools, so quick work on the default pool
   (cache hits, database reads, API calls, dashboard) never waits in line behind it. Before, one
   max(2, cores) pool did everything: in the load test a cached thumbnail fell from 1,004 to 61 req/s
   while 16 renders ran, and an API read from 379 to 2.7 req/s while 8 videos were uploaded.

     co_await express::offload(pools::render(), [...] { ... });   // a transform

   Sizes: TRANSFORM_CONCURRENCY (render) and UPLOAD_CONCURRENCY (upload); Express++'s own
   EXPRESS_POOL_RENDER_THREADS / EXPRESS_POOL_UPLOAD_THREADS / EXPRESS_POOL_THREADS win over them. */

#include <express/offload.hpp>

namespace imagepp::pools {

// image transforms, watermark overlays, AI edits and analysis (CPU heavy, up to seconds)
inline express::Pool &render() { return express::pool("render"); }
// upload checks and saving: images, video / audio (ffprobe, hashing), resumable pieces, URL fetch
inline express::Pool &upload() { return express::pool("upload"); }

// makes both pools with the sizes from config::get(); call once at start, before the server runs
void init();

}  // namespace imagepp::pools

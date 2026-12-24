#pragma once
/* Upload presets (Stage 5): named upload settings, POST /api/v1/presets (admin), used with the
   "preset" upload field.

   {
     "folder": "avatars",                    // where uploads go
     "tags": ["avatar"],                     // added to every upload
     "context": {"source": "signup"},        // custom metadata
     "access": "private",                    // public | private
     "transformation": "w_1024,h_1024,c_fit",// applied to the original BEFORE it is stored (no hints)
     "eager": ["t_avatar", "w_64,h_64,c_fill,r_max,f_webp"],  // made into the cache right after upload
     "onDuplicate": "reuse",                 // allow | reject | reuse (same bytes already stored)
     "allowedFormats": ["jpeg", "png", "webp"],
     "maxBytes": 2000000,                    // smaller than MAX_UPLOAD_SIZE
     "unsigned": true                        // browsers may upload with just {file, preset}: no key,
                                             // no signature (keep the other limits tight!)
   }
   Every field is optional. Fields sent with an upload override folder / access / context and add
   tags; unsigned uploads may only send file + preset.                                              */

#include <express/express.hpp>

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace imagepp::images {

struct Preset {
    std::string name;
    std::optional<std::string> folder;
    std::vector<std::string> tags;
    std::string context;  // stored JSON
    std::optional<std::string> access;
    std::string transformation;
    std::vector<std::string> eager;
    std::string onDuplicate;  // "" = allow
    std::vector<std::string> allowedFormats;
    std::uint64_t maxBytes = 0;
    bool allowUnsigned = false;
    std::string moderation;  // "" = server default, "manual", "auto" (10d), "none" (Stage 10c)

    // throws std::invalid_argument; transformations are checked with `check`
    static Preset fromJson(const std::string &name, const express::Json &j,
                           const std::function<void(const std::string &)> &checkTransformation);
    express::Json toJson() const;
};

bool isPresetName(const std::string &name);
std::vector<std::string> splitEager(const std::string &text);  // "a|b" or "a;b"

}  // namespace imagepp::images

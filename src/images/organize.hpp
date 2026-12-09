#pragma once
/* Rules for folders, tags and custom metadata (Stage 5). All throw std::invalid_argument with a
   message for the client (the routes turn it into HTTP 400).

   folder   "avatars/users": segments of letters, digits, '-', '_'; max 10 levels, 255 characters;
            "" or "/" = top level. Leading / trailing slashes are dropped.
   tags     letters, digits, '-', '_', '.', ':'; 1-64 characters each; at most 30 per image
   context  key-value text: a JSON object of strings ({"alt": "Araham", "userId": "42"}) or
            Cloudinary's "alt=Araham|userId=42". Keys: letters, digits, '-', '_', '.' (1-64);
            values up to 1000 characters; at most 30 keys. Stored as compact JSON.                   */

#include <express/express.hpp>

#include <string>
#include <vector>

namespace imagepp::images {

std::string normalizeFolder(const std::string &folder);
std::vector<std::string> normalizeTags(const std::vector<std::string> &tags);  // validated, sorted, unique
std::vector<std::string> tagsFromCsv(const std::string &csv);                  // "a,b, c"
std::vector<std::string> tagsFromJson(const express::Json &v);                 // ["a","b"] or "a,b"
std::string contextFromText(const std::string &text);                          // JSON or k=v|k=v -> JSON ("" ok)
std::string contextFromJson(const express::Json &v);                           // object -> JSON
express::Json contextToJson(const std::string &stored);                        // "" -> {}

}  // namespace imagepp::images

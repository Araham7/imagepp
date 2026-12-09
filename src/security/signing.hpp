#pragma once
/* Signing (Stage 4): app secrets, signed delivery URLs and signed uploads. Pure functions, no I/O.

   App secret
     secret = base64url( HMAC-SHA256(MASTER_SECRET, "imagepp:app:v1:" + appId + ":" + salt) )
     Never stored: the database keeps only appId + salt. Rotating = new salt = new secret.

   Signed URL (one extra path segment, right after /img/)
     /img/s--<appId>.<mac>--/w_200/<id>                 no expiry
     /img/s--<appId>.<expires>.<mac>--/v2/w_200/<id>     valid until <expires> (unix seconds)
     mac = first 24 chars of base64url( HMAC-SHA256(secret, "url:" + expires + ":" + rest) )
     rest = everything after the s--...-- segment, without a leading "/" ("v2/w_200/<id>").
     Changing any character of the path (size, format, id, version) breaks the signature.

   Signed upload (browser uploads straight to imagepp, the app backend only signs)
     fields: key=<appId>, timestamp=<unix seconds>, signature=<hex>, plus optional id, access
     signature = hex( HMAC-SHA256(secret, "upload:" + "access=private&id=user-42&timestamp=1765...") )
     = every field except file, key and signature, sorted by name, "name=value" joined with "&".  */

#include <cstdint>
#include <map>
#include <optional>
#include <string>

namespace imagepp::security {

std::string deriveSecret(const std::string &masterSecret, const std::string &appId, const std::string &salt);

struct UrlToken {
    std::string appId;
    std::int64_t expires = 0;  // 0 = never
    std::string mac;
};

// "s--ak_x.1765.abc--" -> token; nullopt if the segment is not a signature segment
std::optional<UrlToken> parseUrlToken(const std::string &segment);
bool looksLikeUrlToken(const std::string &segment);

std::string urlMac(const std::string &secret, const std::string &rest, std::int64_t expires);
// the whole segment: "s--<appId>[.<expires>].<mac>--"
std::string urlToken(const std::string &appId, const std::string &secret, const std::string &rest, std::int64_t expires);

// "a=1&b=2" from sorted fields (file / key / signature skipped)
std::string canonicalParams(const std::map<std::string, std::string> &fields);
std::string uploadSignature(const std::string &secret, const std::map<std::string, std::string> &fields);

bool safeEqual(const std::string &a, const std::string &b);  // constant time for equal lengths

}  // namespace imagepp::security

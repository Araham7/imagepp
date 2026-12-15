#pragma once
/* fetchRemote (Stage 5): download an image for "upload from URL" without opening an SSRF hole.

   - only http:// and https://, at most 3 redirects, each one checked again
   - the host name is resolved here and EVERY address must be public: loopback, private (10/8,
     172.16/12, 192.168/16, fc00::/7), link-local (169.254/16 incl. cloud metadata, fe80::/10),
     CGNAT, multicast, reserved ... are refused unless allowPrivate (tests, trusted LANs)
   - curl then connects to exactly the checked address (no second DNS lookup = no DNS rebinding)
   - size capped while downloading; 15 s total timeout
   Blocking: call inside express::offload. Throws FetchError with an HTTP status for the client.  */

#include <cstdint>
#include <stdexcept>
#include <string>
#include <vector>

namespace imagepp::net {

class FetchError : public std::runtime_error {
  public:
    FetchError(int status, const std::string &msg) : std::runtime_error(msg), status_(status) {}
    int status() const { return status_; }

  private:
    int status_;
};

struct FetchOptions {
    std::uint64_t maxBytes = 5 * 1024 * 1024;
    bool allowPrivate = false;
    int timeoutSeconds = 15;
    int maxRedirects = 3;
};

struct Fetched {
    std::string bytes;
    std::string finalUrl;
    std::string fileName;  // last path part of the URL (display only)
};

Fetched fetchRemote(const std::string &url, const FetchOptions &options);

// postJson (Stage 10c, webhooks): POST a JSON body with the same SSRF protections as fetchRemote
// (http/https only, every resolved address checked unless allowPrivate, curl pinned to those
// addresses, no env proxy). Redirects are NOT followed: a 3xx is an answer like any other.
// Never throws for network problems: they come back in `error` (status 0).
struct PostOptions {
    bool allowPrivate = false;
    int timeoutMs = 10000;
    std::uint64_t maxResponseBytes = 64 * 1024;  // the rest of the answer is ignored
};

struct PostResult {
    int status = 0;          // HTTP status, 0 = no answer
    std::string error;       // "" when an HTTP answer came back
    std::string body;        // first maxResponseBytes of the answer
    std::int64_t durationMs = 0;
};

PostResult postJson(const std::string &url, const std::string &body, const std::vector<std::string> &headers,
                    const PostOptions &options);

// checks a URL the way postJson / fetchRemote would (scheme, host, no user:password); throws FetchError(400)
void checkUrlSyntax(const std::string &url);

// true for addresses a server must not fetch from on a user's behalf (exposed for tests)
bool isPrivateAddress(const std::string &ip);

}  // namespace imagepp::net

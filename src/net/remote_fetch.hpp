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

// true for addresses a server must not fetch from on a user's behalf (exposed for tests)
bool isPrivateAddress(const std::string &ip);

}  // namespace imagepp::net

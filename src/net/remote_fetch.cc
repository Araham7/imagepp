#include "net/remote_fetch.hpp"

#include <arpa/inet.h>
#include <curl/curl.h>
#include <netdb.h>
#include <sys/socket.h>

#include <chrono>
#include <cstring>
#include <memory>
#include <mutex>
#include <vector>

namespace imagepp::net {

namespace {

void initCurl() {
    static std::once_flag once;
    std::call_once(once, [] { curl_global_init(CURL_GLOBAL_DEFAULT); });
}

struct UrlParts {
    std::string scheme, host, path;
    long port = 0;
};

UrlParts parse(const std::string &url) {
    std::unique_ptr<CURLU, decltype(&curl_url_cleanup)> u(curl_url(), curl_url_cleanup);
    if (curl_url_set(u.get(), CURLUPART_URL, url.c_str(), 0) != CURLUE_OK) throw FetchError(400, "url: not a valid URL");
    auto get = [&](CURLUPart part) -> std::string {
        char *v = nullptr;
        if (curl_url_get(u.get(), part, &v, part == CURLUPART_PORT ? CURLU_DEFAULT_PORT : 0) != CURLUE_OK || !v) return "";
        std::string s(v);
        curl_free(v);
        return s;
    };
    UrlParts p;
    p.scheme = get(CURLUPART_SCHEME);
    p.host = get(CURLUPART_HOST);
    p.path = get(CURLUPART_PATH);
    std::string port = get(CURLUPART_PORT);
    p.port = port.empty() ? 0 : std::atol(port.c_str());
    if (p.scheme != "http" && p.scheme != "https") throw FetchError(400, "url: only http and https");
    if (p.host.empty()) throw FetchError(400, "url: no host");
    if (!get(CURLUPART_USER).empty() || !get(CURLUPART_PASSWORD).empty()) throw FetchError(400, "url: no user:password@ please");
    return p;
}

std::string resolveRelative(const std::string &base, const std::string &location) {
    std::unique_ptr<CURLU, decltype(&curl_url_cleanup)> u(curl_url(), curl_url_cleanup);
    curl_url_set(u.get(), CURLUPART_URL, base.c_str(), 0);
    if (curl_url_set(u.get(), CURLUPART_URL, location.c_str(), 0) != CURLUE_OK) throw FetchError(502, "remote redirect is not a valid URL");
    char *v = nullptr;
    curl_url_get(u.get(), CURLUPART_URL, &v, 0);
    std::string s = v ? v : "";
    curl_free(v);
    return s;
}

// resolve and check every address; returns them all for CURLOPT_RESOLVE ("1.2.3.4,[2001:db8::1]"),
// so curl can fall back from IPv6 to IPv4 (or back) without another DNS lookup
std::string checkedAddresses(const std::string &host, bool allowPrivate) {
    std::string h = host;
    if (h.size() > 2 && h.front() == '[' && h.back() == ']') h = h.substr(1, h.size() - 2);
    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    addrinfo *res = nullptr;
    if (getaddrinfo(h.c_str(), nullptr, &hints, &res) != 0 || !res) throw FetchError(400, "url: host '" + host + "' not found");
    std::unique_ptr<addrinfo, decltype(&freeaddrinfo)> guard(res, freeaddrinfo);
    std::string first;
    for (addrinfo *a = res; a; a = a->ai_next) {
        char buf[INET6_ADDRSTRLEN] = {};
        if (a->ai_family == AF_INET)
            inet_ntop(AF_INET, &reinterpret_cast<sockaddr_in *>(a->ai_addr)->sin_addr, buf, sizeof buf);
        else if (a->ai_family == AF_INET6)
            inet_ntop(AF_INET6, &reinterpret_cast<sockaddr_in6 *>(a->ai_addr)->sin6_addr, buf, sizeof buf);
        else
            continue;
        if (!allowPrivate && isPrivateAddress(buf))
            throw FetchError(403, "url: '" + host + "' points to a private or local address; refused");
        std::string addr = a->ai_family == AF_INET6 ? "[" + std::string(buf) + "]" : std::string(buf);
        if (first.find(addr) == std::string::npos) first += (first.empty() ? "" : ",") + addr;
    }
    if (first.empty()) throw FetchError(400, "url: host '" + host + "' has no usable address");
    return first;
}

struct Sink {
    std::string data;
    std::uint64_t max;
    bool tooBig = false;
};

size_t onData(char *ptr, size_t size, size_t n, void *userdata) {
    auto *s = static_cast<Sink *>(userdata);
    size_t len = size * n;
    if (s->data.size() + len > s->max) {
        s->tooBig = true;
        return 0;  // abort
    }
    s->data.append(ptr, len);
    return len;
}

}  // namespace

bool isPrivateAddress(const std::string &ip) {
    in_addr v4{};
    if (inet_pton(AF_INET, ip.c_str(), &v4) == 1) {
        std::uint32_t a = ntohl(v4.s_addr);
        auto in = [&](std::uint32_t net, int bits) { return (a >> (32 - bits)) == (net >> (32 - bits)); };
        return in(0x00000000, 8) || in(0x0A000000, 8) || in(0x64400000, 10) || in(0x7F000000, 8) || in(0xA9FE0000, 16) ||
               in(0xAC100000, 12) || in(0xC0000000, 24) || in(0xC0000200, 24) || in(0xC0A80000, 16) || in(0xC6120000, 15) ||
               in(0xC6336400, 24) || in(0xCB007100, 24) || in(0xE0000000, 4) || in(0xF0000000, 4);
    }
    in6_addr v6{};
    if (inet_pton(AF_INET6, ip.c_str(), &v6) == 1) {
        const unsigned char *b = v6.s6_addr;
        bool zeroTo10 = true;
        for (int i = 0; i < 10; i++) zeroTo10 = zeroTo10 && b[i] == 0;
        if (zeroTo10 && b[10] == 0xff && b[11] == 0xff) {  // ::ffff:a.b.c.d
            char buf[INET_ADDRSTRLEN];
            inet_ntop(AF_INET, b + 12, buf, sizeof buf);
            return isPrivateAddress(buf);
        }
        bool allZero = true;
        for (int i = 0; i < 15; i++) allZero = allZero && b[i] == 0;
        if (allZero && (b[15] == 0 || b[15] == 1)) return true;  // :: and ::1
        if ((b[0] & 0xfe) == 0xfc) return true;                  // fc00::/7 unique local
        if (b[0] == 0xfe && (b[1] & 0xc0) == 0x80) return true;  // fe80::/10 link local
        if (b[0] == 0xff) return true;                           // multicast
        if (b[0] == 0x20 && b[1] == 0x01 && b[2] == 0x0d && b[3] == 0xb8) return true;  // documentation
        if (zeroTo10 && b[10] == 0 && b[11] == 0) return true;   // old IPv4-compatible ::a.b.c.d
        return false;
    }
    return true;  // not an address: refuse
}

Fetched fetchRemote(const std::string &startUrl, const FetchOptions &o) {
    initCurl();
    if (startUrl.size() > 2048) throw FetchError(400, "url: too long");
    std::string url = startUrl;
    for (int hop = 0; hop <= o.maxRedirects; hop++) {
        UrlParts p = parse(url);
        std::string ips = checkedAddresses(p.host, o.allowPrivate);
        long port = p.port ? p.port : (p.scheme == "https" ? 443 : 80);

        std::unique_ptr<CURL, decltype(&curl_easy_cleanup)> c(curl_easy_init(), curl_easy_cleanup);
        if (!c) throw FetchError(500, "could not start a download");
        std::string host = p.host;
        if (host.size() > 2 && host.front() == '[') host = host.substr(1, host.size() - 2);
        std::string pin = host + ":" + std::to_string(port) + ":" + ips;
        curl_slist *resolve = curl_slist_append(nullptr, pin.c_str());
        std::unique_ptr<curl_slist, decltype(&curl_slist_free_all)> rguard(resolve, curl_slist_free_all);
        Sink sink{{}, o.maxBytes};
        curl_easy_setopt(c.get(), CURLOPT_URL, url.c_str());
        curl_easy_setopt(c.get(), CURLOPT_RESOLVE, resolve);
        curl_easy_setopt(c.get(), CURLOPT_PROXY, "");  // never via an env proxy: it would resolve (and reach) anything
        curl_easy_setopt(c.get(), CURLOPT_PROTOCOLS_STR, "http,https");
        curl_easy_setopt(c.get(), CURLOPT_FOLLOWLOCATION, 0L);
        curl_easy_setopt(c.get(), CURLOPT_TIMEOUT, static_cast<long>(o.timeoutSeconds));
        curl_easy_setopt(c.get(), CURLOPT_CONNECTTIMEOUT, 5L);
        curl_easy_setopt(c.get(), CURLOPT_NOSIGNAL, 1L);
        curl_easy_setopt(c.get(), CURLOPT_USERAGENT, "imagepp (+https://github.com/Araham7/imagepp)");
        curl_easy_setopt(c.get(), CURLOPT_ACCEPT_ENCODING, "");  // gzip etc. (size is checked after decoding)
        curl_easy_setopt(c.get(), CURLOPT_WRITEFUNCTION, onData);
        curl_easy_setopt(c.get(), CURLOPT_WRITEDATA, &sink);
        curl_easy_setopt(c.get(), CURLOPT_MAXFILESIZE_LARGE, static_cast<curl_off_t>(o.maxBytes));
        CURLcode rc = curl_easy_perform(c.get());
        if (sink.tooBig || rc == CURLE_FILESIZE_EXCEEDED) throw FetchError(413, "remote image is larger than the upload limit");
        if (rc == CURLE_OPERATION_TIMEDOUT) throw FetchError(504, "remote server too slow");
        if (rc != CURLE_OK) throw FetchError(502, std::string("could not download: ") + curl_easy_strerror(rc));
        long code = 0;
        curl_easy_getinfo(c.get(), CURLINFO_RESPONSE_CODE, &code);
        if (code >= 300 && code < 400) {
            char *loc = nullptr;
            curl_easy_getinfo(c.get(), CURLINFO_REDIRECT_URL, &loc);
            if (!loc) throw FetchError(502, "remote redirect without a Location");
            url = resolveRelative(url, loc);
            continue;
        }
        if (code != 200) throw FetchError(502, "remote server answered " + std::to_string(code));
        Fetched f;
        f.bytes = std::move(sink.data);
        f.finalUrl = url;
        auto slash = p.path.rfind('/');
        f.fileName = slash == std::string::npos ? p.path : p.path.substr(slash + 1);
        if (f.fileName.size() > 200) f.fileName.resize(200);
        return f;
    }
    throw FetchError(502, "too many redirects");
}

namespace {
struct CappedSink {
    std::string data;
    std::uint64_t max;
};

size_t onCapped(char *ptr, size_t size, size_t n, void *userdata) {
    auto *s = static_cast<CappedSink *>(userdata);
    size_t len = size * n;
    if (s->data.size() < s->max) s->data.append(ptr, std::min<std::uint64_t>(len, s->max - s->data.size()));
    return len;  // keep reading (and dropping) the rest so the server sees a clean answer
}
}  // namespace

void checkUrlSyntax(const std::string &url) {
    if (url.size() > 2048) throw FetchError(400, "url: too long");
    parse(url);
}

PostResult postJson(const std::string &url, const std::string &body, const std::vector<std::string> &headers,
                    const PostOptions &o) {
    initCurl();
    PostResult r;
    auto start = std::chrono::steady_clock::now();
    auto done = [&] {
        r.durationMs = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
        return r;
    };
    UrlParts p;
    std::string ips;
    try {
        if (url.size() > 2048) throw FetchError(400, "url: too long");
        p = parse(url);
        ips = checkedAddresses(p.host, o.allowPrivate);
    } catch (const FetchError &e) {
        r.error = e.what();
        return done();
    }
    long port = p.port ? p.port : (p.scheme == "https" ? 443 : 80);
    std::unique_ptr<CURL, decltype(&curl_easy_cleanup)> c(curl_easy_init(), curl_easy_cleanup);
    if (!c) {
        r.error = "could not start a request";
        return done();
    }
    std::string host = p.host;
    if (host.size() > 2 && host.front() == '[') host = host.substr(1, host.size() - 2);
    std::string pin = host + ":" + std::to_string(port) + ":" + ips;
    curl_slist *resolve = curl_slist_append(nullptr, pin.c_str());
    std::unique_ptr<curl_slist, decltype(&curl_slist_free_all)> rguard(resolve, curl_slist_free_all);
    curl_slist *hdrs = curl_slist_append(nullptr, "Content-Type: application/json");
    hdrs = curl_slist_append(hdrs, "Expect:");  // no 100-continue round trip
    for (const auto &h : headers) hdrs = curl_slist_append(hdrs, h.c_str());
    std::unique_ptr<curl_slist, decltype(&curl_slist_free_all)> hguard(hdrs, curl_slist_free_all);
    CappedSink sink{{}, o.maxResponseBytes};
    curl_easy_setopt(c.get(), CURLOPT_URL, url.c_str());
    curl_easy_setopt(c.get(), CURLOPT_RESOLVE, resolve);
    curl_easy_setopt(c.get(), CURLOPT_PROXY, "");
    curl_easy_setopt(c.get(), CURLOPT_PROTOCOLS_STR, "http,https");
    curl_easy_setopt(c.get(), CURLOPT_FOLLOWLOCATION, 0L);
    curl_easy_setopt(c.get(), CURLOPT_TIMEOUT_MS, static_cast<long>(o.timeoutMs));
    curl_easy_setopt(c.get(), CURLOPT_CONNECTTIMEOUT_MS, static_cast<long>(std::min(o.timeoutMs, 5000)));
    curl_easy_setopt(c.get(), CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(c.get(), CURLOPT_USERAGENT, "imagepp-webhooks (+https://github.com/Araham7/imagepp)");
    curl_easy_setopt(c.get(), CURLOPT_HTTPHEADER, hdrs);
    curl_easy_setopt(c.get(), CURLOPT_POST, 1L);
    curl_easy_setopt(c.get(), CURLOPT_POSTFIELDS, body.data());
    curl_easy_setopt(c.get(), CURLOPT_POSTFIELDSIZE_LARGE, static_cast<curl_off_t>(body.size()));
    curl_easy_setopt(c.get(), CURLOPT_WRITEFUNCTION, onCapped);
    curl_easy_setopt(c.get(), CURLOPT_WRITEDATA, &sink);
    CURLcode rc = curl_easy_perform(c.get());
    long code = 0;
    curl_easy_getinfo(c.get(), CURLINFO_RESPONSE_CODE, &code);
    r.status = static_cast<int>(code);
    r.body = std::move(sink.data);
    if (rc == CURLE_OPERATION_TIMEDOUT) r.error = "timed out after " + std::to_string(o.timeoutMs) + " ms";
    else if (rc != CURLE_OK) r.error = curl_easy_strerror(rc);
    if (!r.error.empty()) r.status = 0;
    return done();
}

}  // namespace imagepp::net

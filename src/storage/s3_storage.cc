#include "storage/s3_storage.hpp"

#include <curl/curl.h>
#include <openssl/evp.h>
#include <openssl/hmac.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

namespace imagepp::storage {

// ------------------------------------------------------------------ signing helpers

std::string sha256Hex(std::string_view data) {
    unsigned char md[EVP_MAX_MD_SIZE];
    unsigned int n = 0;
    EVP_Digest(data.data(), data.size(), md, &n, EVP_sha256(), nullptr);
    static const char *hex = "0123456789abcdef";
    std::string out;
    for (unsigned i = 0; i < n; i++) {
        out += hex[md[i] >> 4];
        out += hex[md[i] & 15];
    }
    return out;
}

std::string hmacSha256(const std::string &key, std::string_view data) {
    unsigned char out[EVP_MAX_MD_SIZE];
    unsigned int len = 0;
    HMAC(EVP_sha256(), key.data(), static_cast<int>(key.size()), reinterpret_cast<const unsigned char *>(data.data()), data.size(), out,
         &len);
    return std::string(reinterpret_cast<char *>(out), len);
}

std::string uriEncode(std::string_view s, bool keepSlash) {
    static const char *hex = "0123456789ABCDEF";
    std::string out;
    for (unsigned char c : s) {
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~' ||
            (keepSlash && c == '/'))
            out += static_cast<char>(c);
        else {
            out += '%';
            out += hex[c >> 4];
            out += hex[c & 15];
        }
    }
    return out;
}

namespace {

std::string hexOf(const std::string &bin) {
    static const char *hex = "0123456789abcdef";
    std::string out;
    for (unsigned char c : bin) {
        out += hex[c >> 4];
        out += hex[c & 15];
    }
    return out;
}

std::string base64(const unsigned char *p, std::size_t n) {
    std::string out(4 * ((n + 2) / 3) + 1, '\0');
    int len = EVP_EncodeBlock(reinterpret_cast<unsigned char *>(out.data()), p, static_cast<int>(n));
    out.resize(static_cast<std::size_t>(len));
    return out;
}

std::string md5Base64(std::string_view data) {
    unsigned char md[EVP_MAX_MD_SIZE];
    unsigned int n = 0;
    EVP_Digest(data.data(), data.size(), md, &n, EVP_md5(), nullptr);
    return base64(md, n);
}

std::string sha256File(const std::string &path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) throw StorageError("cannot read '" + path + "'");
    std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> ctx(EVP_MD_CTX_new(), EVP_MD_CTX_free);
    EVP_DigestInit_ex(ctx.get(), EVP_sha256(), nullptr);
    std::vector<char> buf(1 << 16);
    while (in) {
        in.read(buf.data(), static_cast<std::streamsize>(buf.size()));
        if (in.gcount() > 0) EVP_DigestUpdate(ctx.get(), buf.data(), static_cast<std::size_t>(in.gcount()));
    }
    unsigned char md[EVP_MAX_MD_SIZE];
    unsigned int n = 0;
    EVP_DigestFinal_ex(ctx.get(), md, &n);
    return hexOf(std::string(reinterpret_cast<char *>(md), n));
}

void curlInit() {
    static std::once_flag once;
    std::call_once(once, [] { curl_global_init(CURL_GLOBAL_DEFAULT); });
}

std::string lower(std::string s) {
    for (auto &c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string trim(std::string s) {
    while (!s.empty() && (s.back() == '\r' || s.back() == '\n' || s.back() == ' ')) s.pop_back();
    std::size_t i = 0;
    while (i < s.size() && s[i] == ' ') i++;
    return s.substr(i);
}

// every <tag>...</tag> in a (simple, trusted-shape) XML answer
std::vector<std::string> xmlAll(const std::string &xml, const std::string &tag) {
    std::vector<std::string> out;
    std::string open = "<" + tag + ">", close = "</" + tag + ">";
    std::size_t pos = 0;
    while ((pos = xml.find(open, pos)) != std::string::npos) {
        auto end = xml.find(close, pos);
        if (end == std::string::npos) break;
        out.push_back(xml.substr(pos + open.size(), end - pos - open.size()));
        pos = end + close.size();
    }
    return out;
}

std::string xmlUnescape(std::string s) {
    const std::pair<const char *, const char *> map[] = {{"&lt;", "<"}, {"&gt;", ">"}, {"&quot;", "\""}, {"&apos;", "'"}, {"&amp;", "&"}};
    for (auto [from, to] : map) {
        std::size_t p = 0;
        std::string f(from);
        while ((p = s.find(f, p)) != std::string::npos) {
            s.replace(p, f.size(), to);
            p += 1;
        }
    }
    return s;
}

struct Io {
    std::string *body = nullptr;
    FILE *out = nullptr;
    FILE *in = nullptr;
    std::string_view src;
    std::size_t srcPos = 0;
    S3Storage::Response *res = nullptr;
};

std::size_t onWrite(char *p, std::size_t sz, std::size_t n, void *ud) {
    auto *io = static_cast<Io *>(ud);
    if (io->out) return std::fwrite(p, 1, sz * n, io->out);
    io->body->append(p, sz * n);
    return sz * n;
}

std::size_t onRead(char *p, std::size_t sz, std::size_t n, void *ud) {
    auto *io = static_cast<Io *>(ud);
    if (io->in) return std::fread(p, 1, sz * n, io->in);
    std::size_t left = io->src.size() - io->srcPos, take = std::min(left, sz * n);
    std::memcpy(p, io->src.data() + io->srcPos, take);
    io->srcPos += take;
    return take;
}

std::size_t onHeader(char *p, std::size_t sz, std::size_t n, void *ud) {
    auto *io = static_cast<Io *>(ud);
    std::string line(p, sz * n);
    auto colon = line.find(':');
    if (colon != std::string::npos) {
        auto name = lower(line.substr(0, colon));
        auto value = trim(line.substr(colon + 1));
        if (name == "etag") io->res->etag = value;
        else if (name == "last-modified") io->res->lastModified = value;
        else if (name == "content-length") io->res->contentLength = std::strtoull(value.c_str(), nullptr, 10);
    }
    return sz * n;
}

std::string amzDate(std::time_t t, bool dateOnly) {
    std::tm tm{};
    gmtime_r(&t, &tm);
    char buf[32];
    std::strftime(buf, sizeof buf, dateOnly ? "%Y%m%d" : "%Y%m%dT%H%M%SZ", &tm);
    return buf;
}

}  // namespace

std::string signV4(const std::string &method, const std::string &canonicalUri, const std::string &query,
                   const std::vector<std::pair<std::string, std::string>> &headers, const std::string &payloadHash,
                   const std::string &date, const std::string &region, const std::string &accessKey, const std::string &secretKey) {
    std::string day = date.substr(0, 8);
    std::string canonHeaders, signedHeaders;
    for (const auto &[k, v] : headers) {
        canonHeaders += k + ":" + v + "\n";
        signedHeaders += (signedHeaders.empty() ? "" : ";") + k;
    }
    std::string canonical = method + "\n" + canonicalUri + "\n" + query + "\n" + canonHeaders + "\n" + signedHeaders + "\n" + payloadHash;
    std::string scope = day + "/" + region + "/s3/aws4_request";
    std::string toSign = "AWS4-HMAC-SHA256\n" + date + "\n" + scope + "\n" + sha256Hex(canonical);
    std::string k = hmacSha256("AWS4" + secretKey, day);
    k = hmacSha256(k, region);
    k = hmacSha256(k, "s3");
    k = hmacSha256(k, "aws4_request");
    return "AWS4-HMAC-SHA256 Credential=" + accessKey + "/" + scope + ", SignedHeaders=" + signedHeaders +
           ", Signature=" + hexOf(hmacSha256(k, toSign));
}

// ------------------------------------------------------------------ S3Storage

S3Storage::S3Storage(S3Options o) : o_(std::move(o)) {
    curlInit();
    std::string ep = o_.endpoint.empty() ? "https://s3." + o_.region + ".amazonaws.com" : o_.endpoint;
    auto sep = ep.find("://");
    scheme_ = ep.substr(0, sep);
    std::string rest = ep.substr(sep + 3);
    auto slash = rest.find('/');
    host_ = rest.substr(0, slash);
    basePath_ = slash == std::string::npos ? "" : rest.substr(slash);
    while (!basePath_.empty() && basePath_.back() == '/') basePath_.pop_back();
    if (!o_.pathStyle) host_ = o_.bucket + "." + host_;
}

std::string S3Storage::describe() const { return "s3://" + o_.bucket + (o_.prefix.empty() ? "" : "/" + o_.prefix); }

std::string S3Storage::objectKey(const std::string &key) const {
    validateKey(key);
    return o_.prefix.empty() ? key : o_.prefix + "/" + key;
}

S3Storage::Response S3Storage::send(const Request &r) const {
    std::string path = basePath_ + (o_.pathStyle ? "/" + o_.bucket : "") + (r.key.empty() ? (o_.pathStyle ? "" : "/") : "/" + r.key);
    std::string canonicalUri = uriEncode(path, true);
    std::string payloadHash = !r.bodyFile.empty() ? sha256File(r.bodyFile) : sha256Hex(r.body);
    std::uint64_t fileSize = 0;
    if (!r.bodyFile.empty()) {
        std::ifstream f(r.bodyFile, std::ios::binary | std::ios::ate);
        fileSize = static_cast<std::uint64_t>(f.tellg());
        if (fileSize > 5ull * 1024 * 1024 * 1024) throw StorageError("s3: a file over 5 GB can't go up in one PUT");
    }

    for (int attempt = 0;; attempt++) {
        std::time_t now = std::time(nullptr);
        std::string date = amzDate(now, false);
        // headers to sign, sorted by name
        std::vector<std::pair<std::string, std::string>> h;
        if (!r.contentMd5.empty()) h.emplace_back("content-md5", r.contentMd5);
        if (!r.contentType.empty()) h.emplace_back("content-type", r.contentType);
        h.emplace_back("host", host_);
        h.emplace_back("x-amz-content-sha256", payloadHash);
        h.emplace_back("x-amz-date", date);
        std::string auth = signV4(r.method, canonicalUri, r.query, h, payloadHash, date, o_.region, o_.accessKey, o_.secretKey);

        std::unique_ptr<CURL, decltype(&curl_easy_cleanup)> c(curl_easy_init(), curl_easy_cleanup);
        if (!c) throw StorageError("s3: curl_easy_init failed");
        struct curl_slist *list = nullptr;
        for (const auto &[k2, v] : h)
            if (k2 != "host") list = curl_slist_append(list, (k2 + ": " + v).c_str());
        list = curl_slist_append(list, ("Authorization: " + auth).c_str());
        if (!r.range.empty()) list = curl_slist_append(list, ("Range: " + r.range).c_str());
        list = curl_slist_append(list, "Expect:");
        std::unique_ptr<curl_slist, decltype(&curl_slist_free_all)> guard(list, curl_slist_free_all);

        Response res;
        Io io;
        io.body = &res.body;
        io.res = &res;
        io.src = r.body;
        std::unique_ptr<FILE, decltype(&std::fclose)> inFile(nullptr, std::fclose), outFile(nullptr, std::fclose);
        std::string url = scheme_ + "://" + host_ + canonicalUri + (r.query.empty() ? "" : "?" + r.query);
        curl_easy_setopt(c.get(), CURLOPT_URL, url.c_str());
        curl_easy_setopt(c.get(), CURLOPT_HTTPHEADER, list);
        curl_easy_setopt(c.get(), CURLOPT_NOSIGNAL, 1L);
        curl_easy_setopt(c.get(), CURLOPT_CONNECTTIMEOUT, 10L);
        curl_easy_setopt(c.get(), CURLOPT_TIMEOUT, o_.timeoutSeconds + static_cast<long>(fileSize / (1 << 20)));
        curl_easy_setopt(c.get(), CURLOPT_WRITEFUNCTION, onWrite);
        curl_easy_setopt(c.get(), CURLOPT_WRITEDATA, &io);
        curl_easy_setopt(c.get(), CURLOPT_HEADERFUNCTION, onHeader);
        curl_easy_setopt(c.get(), CURLOPT_HEADERDATA, &io);
        curl_easy_setopt(c.get(), CURLOPT_PROTOCOLS_STR, "http,https");
        if (r.method == "HEAD") curl_easy_setopt(c.get(), CURLOPT_NOBODY, 1L);
        else if (r.method == "PUT" || r.method == "POST") {
            if (!r.bodyFile.empty()) {
                inFile.reset(std::fopen(r.bodyFile.c_str(), "rb"));
                if (!inFile) throw StorageError("cannot read '" + r.bodyFile + "'");
                io.in = inFile.get();
            }
            curl_easy_setopt(c.get(), CURLOPT_UPLOAD, 1L);
            if (r.method == "POST") curl_easy_setopt(c.get(), CURLOPT_CUSTOMREQUEST, "POST");
            curl_easy_setopt(c.get(), CURLOPT_READFUNCTION, onRead);
            curl_easy_setopt(c.get(), CURLOPT_READDATA, &io);
            curl_easy_setopt(c.get(), CURLOPT_INFILESIZE_LARGE, static_cast<curl_off_t>(r.bodyFile.empty() ? r.body.size() : fileSize));
        } else if (r.method != "GET") curl_easy_setopt(c.get(), CURLOPT_CUSTOMREQUEST, r.method.c_str());
        if (!r.outFile.empty()) {
            outFile.reset(std::fopen(r.outFile.c_str(), "wb"));
            if (!outFile) throw StorageError("cannot write '" + r.outFile + "'");
            io.out = outFile.get();
        }
        CURLcode rc = curl_easy_perform(c.get());
        if (rc == CURLE_OK) curl_easy_getinfo(c.get(), CURLINFO_RESPONSE_CODE, &res.status);
        bool retry = rc != CURLE_OK || res.status >= 500 || res.status == 429;
        if (retry && attempt < 3) {
            std::this_thread::sleep_for(std::chrono::milliseconds(200 << attempt));
            continue;
        }
        if (rc != CURLE_OK) throw StorageError(std::string("s3: ") + curl_easy_strerror(rc));
        if (outFile) {
            outFile.reset();
            if (res.status < 200 || res.status >= 300) {
                std::ifstream err(r.outFile, std::ios::binary);
                res.body.assign(std::istreambuf_iterator<char>(err), {});
            }
        }
        return res;
    }
}

namespace {
[[noreturn]] void fail(const char *what, const S3Storage::Response &r) {
    auto code = xmlAll(r.body, "Code");
    auto msg = xmlAll(r.body, "Message");
    throw StorageError(std::string("s3 ") + what + ": HTTP " + std::to_string(r.status) + (code.empty() ? "" : " " + code[0]) +
                       (msg.empty() ? "" : " (" + msg[0] + ")"));
}
}  // namespace

void S3Storage::put(const std::string &key, std::string_view bytes) {
    Request r;
    r.method = "PUT";
    r.key = objectKey(key);
    r.body = bytes;
    auto res = send(r);
    if (res.status != 200) fail("put", res);
}

void S3Storage::putFile(const std::string &key, const std::string &path) {
    std::error_code ec;
    auto size = std::filesystem::file_size(path, ec);
    if (ec) throw StorageError("cannot read '" + path + "'");
    if (size > o_.multipartThreshold) return putMultipart(key, path, size);
    Request r;
    r.method = "PUT";
    r.key = objectKey(key);
    r.bodyFile = path;
    auto res = send(r);
    if (res.status != 200) fail("put", res);
}

// a big file in parts (S3 multipart upload): any size up to 5 TB, parts of 16 MB or more (at most
// 10000), one part in memory at a time; on any failure the upload is aborted (no half objects).
void S3Storage::putMultipart(const std::string &key, const std::string &path, std::uint64_t size) {
    std::string objKey = objectKey(key);
    Request init;
    init.method = "POST";
    init.key = objKey;
    init.query = "uploads=";
    auto ir = send(init);
    auto ids = xmlAll(ir.body, "UploadId");
    if (ir.status != 200 || ids.empty()) fail("start multipart upload", ir);
    std::string uploadId = xmlUnescape(ids[0]);
    std::string qid = "uploadId=" + uriEncode(uploadId, false);
    auto abort = [&] {
        try {
            Request a;
            a.method = "DELETE";
            a.key = objKey;
            a.query = qid;
            send(a);
        } catch (...) {
        }
    };
    try {
        std::uint64_t partSize = std::max<std::uint64_t>(o_.partSize, (size + 9999) / 10000);
        std::ifstream in(path, std::ios::binary);
        if (!in) throw StorageError("cannot read '" + path + "'");
        std::string xml = "<CompleteMultipartUpload>";
        std::string buf;
        int n = 0;
        for (std::uint64_t off = 0; off < size; off += partSize) {
            n++;
            buf.resize(static_cast<std::size_t>(std::min(partSize, size - off)));
            in.read(buf.data(), static_cast<std::streamsize>(buf.size()));
            if (static_cast<std::uint64_t>(in.gcount()) != buf.size()) throw StorageError("could not read '" + path + "'");
            Request p;
            p.method = "PUT";
            p.key = objKey;
            p.query = "partNumber=" + std::to_string(n) + "&" + qid;
            p.body = buf;
            auto pr = send(p);
            if (pr.status != 200 || pr.etag.empty()) fail("upload part", pr);
            xml += "<Part><PartNumber>" + std::to_string(n) + "</PartNumber><ETag>" + pr.etag + "</ETag></Part>";
        }
        xml += "</CompleteMultipartUpload>";
        Request done;
        done.method = "POST";
        done.key = objKey;
        done.query = qid;
        done.body = xml;
        done.contentType = "application/xml";
        auto dr = send(done);
        // S3 may answer 200 with an <Error> inside
        if (dr.status != 200 || dr.body.find("<Error>") != std::string::npos) fail("finish multipart upload", dr);
    } catch (...) {
        abort();
        throw;
    }
}

std::optional<std::string> S3Storage::get(const std::string &key) const {
    Request r;
    r.key = objectKey(key);
    auto res = send(r);
    if (res.status == 404) return std::nullopt;
    if (res.status != 200) fail("get", res);
    return std::move(res.body);
}

bool S3Storage::getToFile(const std::string &key, const std::string &path) const {
    Request r;
    r.key = objectKey(key);
    r.outFile = path;
    auto res = send(r);
    if (res.status == 404) {
        std::remove(path.c_str());
        return false;
    }
    if (res.status != 200) fail("get", res);
    return true;
}

std::optional<std::string> S3Storage::getRange(const std::string &key, std::uint64_t offset, std::uint64_t length) const {
    if (length == 0) return std::string();
    Request r;
    r.key = objectKey(key);
    r.range = "bytes=" + std::to_string(offset) + "-" + std::to_string(offset + length - 1);
    auto res = send(r);
    if (res.status == 404 || res.status == 416) return std::nullopt;
    if (res.status == 200) {  // a server that ignores Range
        if (offset >= res.body.size()) return std::nullopt;
        return res.body.substr(static_cast<std::size_t>(offset), static_cast<std::size_t>(length));
    }
    if (res.status != 206) fail("get range", res);
    return std::move(res.body);
}

std::optional<ObjectInfo> S3Storage::stat(const std::string &key) const {
    Request r;
    r.method = "HEAD";
    r.key = objectKey(key);
    auto res = send(r);
    if (res.status == 404) return std::nullopt;
    if (res.status != 200) fail("head", res);
    ObjectInfo info;
    info.key = key;
    info.size = res.contentLength;
    info.modifiedAt = res.lastModified.empty() ? 0 : static_cast<std::int64_t>(curl_getdate(res.lastModified.c_str(), nullptr));
    return info;
}

bool S3Storage::remove(const std::string &key) {
    if (!stat(key)) return false;
    Request r;
    r.method = "DELETE";
    r.key = objectKey(key);
    auto res = send(r);
    if (res.status != 204 && res.status != 200 && res.status != 404) fail("delete", res);
    return true;
}

std::size_t S3Storage::removePrefix(const std::string &prefix) {
    std::string full = objectKey(prefix) + "/";
    std::size_t removed = 0;
    std::string token;
    for (;;) {
        Request l;
        l.query = (token.empty() ? "" : "continuation-token=" + uriEncode(token, false) + "&") + "list-type=2&max-keys=1000&prefix=" +
                  uriEncode(full, false);
        auto res = send(l);
        if (res.status != 200) fail("list", res);
        auto keys = xmlAll(res.body, "Key");
        if (!keys.empty()) {
            std::string xml = "<?xml version=\"1.0\" encoding=\"UTF-8\"?><Delete><Quiet>true</Quiet>";
            for (const auto &k : keys) xml += "<Object><Key>" + k + "</Key></Object>";  // still XML-escaped as listed
            xml += "</Delete>";
            Request d;
            d.method = "POST";
            d.query = "delete=";
            d.body = xml;
            d.contentMd5 = md5Base64(xml);
            d.contentType = "application/xml";
            auto dr = send(d);
            if (dr.status != 200) {
                // a store without DeleteObjects: one by one
                for (const auto &k : keys) {
                    Request one;
                    one.method = "DELETE";
                    one.key = xmlUnescape(k);
                    auto r1 = send(one);
                    if (r1.status != 204 && r1.status != 200 && r1.status != 404) fail("delete", r1);
                }
            }
            removed += keys.size();
        }
        auto truncated = xmlAll(res.body, "IsTruncated");
        auto next = xmlAll(res.body, "NextContinuationToken");
        if (truncated.empty() || truncated[0] != "true" || next.empty()) break;
        token = xmlUnescape(next[0]);
    }
    return removed;
}

void S3Storage::healthCheck() const {
    Request r;
    r.method = "HEAD";
    auto res = send(r);
    if (res.status != 200) throw StorageError("s3 bucket '" + o_.bucket + "' answered HTTP " + std::to_string(res.status));
}

}  // namespace imagepp::storage

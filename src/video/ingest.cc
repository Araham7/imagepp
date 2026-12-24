#include "video/ingest.hpp"

#include <express/crypto.hpp>

#include <fstream>

namespace imagepp::video {

std::string sha256File(const std::string &path, std::uint64_t *size) {
    std::ifstream in(path, std::ios::binary);
    if (!in) throw MediaError(500, "Cannot read the upload");
    auto h = express::crypto::createHash("sha256");
    std::string buf(1 << 20, '\0');
    std::uint64_t total = 0;
    while (in) {
        in.read(buf.data(), static_cast<std::streamsize>(buf.size()));
        auto n = static_cast<std::size_t>(in.gcount());
        if (!n) break;
        h.update(std::string(buf.data(), n), "binary");
        total += n;
    }
    if (size) *size = total;
    return h.digest("hex");
}

Ingested ingest(const std::string &path, std::shared_ptr<TempFile> keep, const Sniff &s, bool strip) {
    Ingested out;
    out.probe = probe(path, s);
    if (strip) {
        auto cleaned = std::make_shared<TempFile>(out.probe.ext);
        clean(path, out.probe, cleaned->path());
        // the copy must still be the same video (a broken stream copy fails the second probe)
        Sniff again = s;
        auto p2 = probe(cleaned->path(), again);
        p2.format = out.probe.format;  // the brand may change (isom -> mp4): keep what the upload was
        p2.mime = out.probe.mime;
        p2.ext = out.probe.ext;
        out.probe = p2;
        out.file = cleaned;
        out.path = cleaned->path();
    } else {
        out.file = std::move(keep);
        out.path = path;
    }
    out.hash = sha256File(out.path, &out.size);
    if (out.probe.kind == "video") {
        try {
            out.poster = frame(out.path, out.probe, std::min<std::int64_t>(5000, out.probe.durationMs / 10));
        } catch (const MediaError &) {
            out.poster.clear();  // a video without a decodable frame still uploads (no placeholder)
        }
    }
    return out;
}

std::vector<std::string> sampleFrames(const std::string &path, const Probe &p, int count) {
    std::vector<std::string> out;
    if (p.kind != "video" || count <= 0) return out;
    for (int i = 0; i < count; i++) {
        std::int64_t at = p.durationMs * (2 * i + 1) / (2 * count);  // middles of equal parts
        try {
            out.push_back(frame(path, p, at));
        } catch (const MediaError &) {
        }
    }
    return out;
}

}  // namespace imagepp::video

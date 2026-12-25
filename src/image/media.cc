#include "image/media.hpp"

#include <algorithm>
#include <mutex>

namespace imagepp::image {

namespace {
MediaOptions gOptions;
std::mutex gMu;
}  // namespace

void setMediaOptions(const MediaOptions &o) {
    std::lock_guard<std::mutex> lk(gMu);
    gOptions = o;
    vipspp::configure({.concurrency = std::max(1, o.libvipsThreads), .allowPdf = o.allowPdf});
}

const MediaOptions &mediaOptions() { return gOptions; }

vipspp::LoadOptions baseLoadOptions() {
    const auto &m = mediaOptions();
    vipspp::LoadOptions o;
    o.timeoutMs = m.timeoutMs;
    o.allowPdf = m.allowPdf;
    return o;
}

MediaInfo probeUpload(std::string_view bytes, Info &info) {
    const auto &m = mediaOptions();
    MediaInfo out;
    if (info.format == Format::Pdf) {
        if (!m.allowPdf) throw MediaError(415, "PDF uploads are switched off on this server (ALLOW_PDF=true allows them)");
        vipspp::Info pi;
        try {
            pi = vipspp::metadata(bytes, {.allowPdf = true});
        } catch (const vipspp::Error &e) {
            throw MediaError(422, std::string("Not a readable PDF: ") + e.what());
        }
        if (pi.pages > m.maxPdfPages)
            throw MediaError(422, "The PDF has " + std::to_string(pi.pages) + " pages; the limit is " + std::to_string(m.maxPdfPages));
        if (pi.width < 1 || pi.height < 1 || pi.width > 20000 || pi.height > 20000)
            throw MediaError(422, "The PDF's first page has an unusable size");
        info.width = pi.width;
        info.height = pi.height;
        out.pages = pi.pages;
        return out;
    }
    if (info.format == Format::Gif || info.format == Format::Webp) {
        vipspp::Info vi;
        try {
            vi = vipspp::metadata(bytes);
        } catch (const vipspp::Error &e) {
            throw MediaError(422, std::string("The image can't be read: ") + e.what());
        }
        if (vi.pages > m.maxFrames)
            throw MediaError(422, "The animation has " + std::to_string(vi.pages) + " frames; the limit is " +
                                      std::to_string(m.maxFrames) + " (MAX_FRAMES)");
        std::uint64_t px = std::uint64_t(vi.width) * std::uint64_t(vi.height) * std::uint64_t(std::max(1, vi.pages));
        if (vi.pages > 1 && px > m.maxAnimationPixels)
            throw MediaError(422, "The animation is " + std::to_string(vi.width) + "x" + std::to_string(vi.height) + " x " +
                                      std::to_string(vi.pages) + " frames; the limit is " + std::to_string(m.maxAnimationPixels) +
                                      " pixels in all frames together (MAX_ANIMATION_PIXELS)");
        out.pages = std::max(1, vi.pages);
        for (int d : vi.delays) out.durationMs += d;
        out.loop = vi.loop;
    }
    return out;
}

MediaInfo mediaOf(std::string_view bytes) {
    MediaInfo out;
    try {
        bool pdf = bytes.size() >= 5 && bytes.substr(0, 5) == "%PDF-";
        auto vi = vipspp::metadata(bytes, {.allowPdf = pdf && mediaOptions().allowPdf});
        out.pages = std::max(1, vi.pages);
        for (int d : vi.delays) out.durationMs += d;
        out.loop = vi.loop;
    } catch (const std::exception &) {
    }
    return out;
}

}  // namespace imagepp::image

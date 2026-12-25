#include "video/peaks.hpp"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <limits>
#include <memory>
#include <stdexcept>

namespace imagepp::video {

namespace {

// `points` parts of (nearly) equal size, fixed before reading from the number of samples: part i holds
// the samples from floor(i * n / points) to floor((i + 1) * n / points). Fewer samples than points:
// one sample per part.
struct Folder {
    Peaks p;
    std::int64_t total = 0, seen = 0, nextEnd = 0;
    int parts = 1, part = 0;
    int lo = std::numeric_limits<int>::max(), hi = std::numeric_limits<int>::min();
    Folder(std::int64_t samples, int points, int rate) : total(samples) {
        points = std::clamp(points, kPeaksMin, kPeaksMax);
        parts = static_cast<int>(std::max<std::int64_t>(1, std::min<std::int64_t>(points, samples)));
        p.sampleRate = rate;
        p.samplesPerPixel = static_cast<int>(std::max<std::int64_t>(1, (samples + parts / 2) / parts));
        p.data.reserve(static_cast<std::size_t>(parts) * 2);
        nextEnd = boundary(1);
    }
    std::int64_t boundary(int k) const { return total * k / parts; }
    void add(std::int16_t s) {
        lo = std::min<int>(lo, s);
        hi = std::max<int>(hi, s);
        if (++seen >= nextEnd) flush();
    }
    void flush() {
        if (lo > hi) return;  // nothing in this part
        // 16 -> 8 bits: an arithmetic shift keeps the sign (-32768 -> -128, 32767 -> 127)
        p.data.push_back(lo >> 8);
        p.data.push_back(hi >> 8);
        part++;
        nextEnd = part < parts ? boundary(part + 1) : std::numeric_limits<std::int64_t>::max();
        lo = std::numeric_limits<int>::max();
        hi = std::numeric_limits<int>::min();
    }
};

}  // namespace

Peaks peaksFromSamples(const std::vector<std::int16_t> &samples, int points, int sampleRate) {
    Folder f(static_cast<std::int64_t>(samples.size()), points, sampleRate);
    for (auto s : samples) f.add(s);
    f.flush();
    return f.p;
}

Peaks peaksFromPcm(const std::string &path, int points, int sampleRate) {
    std::error_code ec;
    auto bytes = std::filesystem::file_size(path, ec);
    if (ec) throw std::runtime_error("cannot read the decoded sound");
    Folder f(static_cast<std::int64_t>(bytes / 2), points, sampleRate);
    std::unique_ptr<std::FILE, int (*)(std::FILE *)> file(std::fopen(path.c_str(), "rb"), std::fclose);
    if (!file) throw std::runtime_error("cannot open the decoded sound");
    std::vector<unsigned char> buf(1 << 16);
    std::size_t carry = 0;  // an odd byte left over from the last read
    while (true) {
        std::size_t got = std::fread(buf.data() + carry, 1, buf.size() - carry, file.get());
        std::size_t have = carry + got;
        std::size_t whole = have / 2 * 2;
        for (std::size_t i = 0; i < whole; i += 2)
            f.add(static_cast<std::int16_t>(static_cast<std::uint16_t>(buf[i]) | (static_cast<std::uint16_t>(buf[i + 1]) << 8)));
        carry = have - whole;
        if (carry) buf[0] = buf[whole];
        if (got == 0) break;
    }
    f.flush();
    return f.p;
}

std::string peaksJson(const Peaks &p, std::int64_t durationMs) {
    std::string out = "{\"version\":2,\"channels\":1,\"sample_rate\":" + std::to_string(p.sampleRate) +
                      ",\"samples_per_pixel\":" + std::to_string(p.samplesPerPixel) + ",\"bits\":8,\"length\":" + std::to_string(p.length()) +
                      ",\"duration_ms\":" + std::to_string(std::max<std::int64_t>(0, durationMs)) + ",\"data\":[";
    for (std::size_t i = 0; i < p.data.size(); i++) out += (i ? "," : "") + std::to_string(p.data[i]);
    out += "]}";
    return out;
}

}  // namespace imagepp::video

#include "video/tracks.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <regex>

namespace imagepp::video {

namespace {

std::vector<std::string> lines(std::string_view text) {
    std::vector<std::string> out;
    std::string cur;
    for (std::size_t i = 0; i < text.size(); i++) {
        char c = text[i];
        if (c == '\r') {
            if (i + 1 < text.size() && text[i + 1] == '\n') i++;
            out.push_back(cur);
            cur.clear();
        } else if (c == '\n') {
            out.push_back(cur);
            cur.clear();
        } else if (c == '\0') {
            cur += "\xEF\xBF\xBD";  // U+FFFD, as the WebVTT parser does
        } else {
            cur += c;
        }
    }
    out.push_back(cur);
    return out;
}

std::string trim(const std::string &s) {
    std::size_t a = s.find_first_not_of(" \t");
    if (a == std::string::npos) return "";
    std::size_t b = s.find_last_not_of(" \t");
    return s.substr(a, b - a + 1);
}

bool blank(const std::string &s) { return trim(s).empty(); }

// valid UTF-8? (the text goes into JSON and players)
bool utf8(std::string_view s) {
    std::size_t i = 0;
    while (i < s.size()) {
        unsigned char c = static_cast<unsigned char>(s[i]);
        int n;
        if (c < 0x80) n = 0;
        else if ((c >> 5) == 0x6 && c >= 0xC2) n = 1;
        else if ((c >> 4) == 0xE) n = 2;
        else if ((c >> 3) == 0x1E && c <= 0xF4) n = 3;
        else return false;
        if (n > 0 && i + static_cast<std::size_t>(n) >= s.size()) return false;
        for (int k = 1; k <= n; k++)
            if ((static_cast<unsigned char>(s[i + k]) >> 6) != 0x2) return false;
        i += static_cast<std::size_t>(n) + 1;
    }
    return true;
}

std::size_t chars(const std::string &s) {  // UTF-8 code points
    std::size_t n = 0;
    for (unsigned char c : s)
        if ((c >> 6) != 0x2) n++;
    return n;
}

// "a --> b settings" -> times + settings (std::nullopt when this is not a timing line)
struct Timing {
    std::int64_t start = 0, end = 0;
    std::string rest;
};
std::optional<Timing> timing(const std::string &line) {
    auto arrow = line.find("-->");
    if (arrow == std::string::npos) return std::nullopt;
    std::string a = trim(line.substr(0, arrow));
    std::string b = trim(line.substr(arrow + 3));
    std::string rest;
    auto sp = b.find_first_of(" \t");
    if (sp != std::string::npos) {
        rest = trim(b.substr(sp));
        b = b.substr(0, sp);
    }
    auto s = parseStamp(a), e = parseStamp(b);
    if (!s || !e) return std::nullopt;
    return Timing{*s, *e, rest};
}

// only the standard cue settings, each once
std::string cleanSettings(const std::string &rest) {
    static const std::regex one(R"(^(vertical:(rl|lr)|line:-?[0-9]+(\.[0-9]+)?%?(,(start|center|end))?|position:[0-9]+(\.[0-9]+)?%(,(line-left|center|line-right|auto))?|size:[0-9]+(\.[0-9]+)?%|align:(start|center|end|left|right))$)");
    std::string out, seen;
    std::size_t i = 0;
    while (i < rest.size()) {
        while (i < rest.size() && (rest[i] == ' ' || rest[i] == '\t')) i++;
        std::size_t j = i;
        while (j < rest.size() && rest[j] != ' ' && rest[j] != '\t') j++;
        std::string tok = rest.substr(i, j - i);
        i = j;
        if (tok.empty() || tok.size() > 40 || !std::regex_match(tok, one)) continue;
        std::string name = tok.substr(0, tok.find(':')) + ";";
        if (seen.find(name) != std::string::npos) continue;
        seen += name;
        out += (out.empty() ? "" : " ") + tok;
    }
    return out;
}

// SubRip extras that WebVTT doesn't have: <font ...> tags and {\an8}-style positions
std::string srtText(std::string s) {
    static const std::regex font(R"(</?font[^>]*>)", std::regex::icase);
    static const std::regex ass(R"(\{\\[^}]*\})");
    s = std::regex_replace(s, font, "");
    s = std::regex_replace(s, ass, "");
    return s;
}

// a cue's text may not hold "-->" (it would end the cue for every reader); an empty line would too
std::string safeText(std::string s) {
    std::size_t p;
    while ((p = s.find("-->")) != std::string::npos) s.replace(p, 3, "--&gt;");
    return s;
}

// a title: tags out, entities read, one line, trimmed
std::string plainTitle(std::string s) {
    static const std::regex tag(R"(<[^>]*>)");
    s = std::regex_replace(s, tag, "");
    for (auto [from, to] : {std::pair{"&amp;", "&"}, {"&lt;", "<"}, {"&gt;", ">"}, {"&nbsp;", " "}, {"&quot;", "\""}, {"&#39;", "'"}}) {
        std::size_t p = 0;
        std::string f(from), t(to);
        while ((p = s.find(f, p)) != std::string::npos) {
            s.replace(p, f.size(), t);
            p += t.size();
        }
    }
    for (auto &c : s)
        if (c == '\n' || c == '\t') c = ' ';
    std::string out;
    for (char c : s)
        if (!(c == ' ' && !out.empty() && out.back() == ' ')) out += c;
    return trim(out);
}

void checkCue(const Cue &c, std::size_t n) {
    if (c.endMs <= c.startMs)
        throw TrackError("cue " + std::to_string(n) + " (" + stamp(c.startMs) + "): its end must come after its start");
    if (chars(c.text) > kMaxCueText) throw TrackError("cue " + std::to_string(n) + ": text over " + std::to_string(kMaxCueText) + " characters");
}

std::vector<Cue> parseVtt(const std::vector<std::string> &ls, std::size_t maxCues) {
    std::vector<Cue> cues;
    std::size_t i = 1;  // after the WEBVTT line (its header lines run to the first blank line)
    while (i < ls.size() && !blank(ls[i])) {
        if (ls[i].find("-->") != std::string::npos) throw TrackError("line " + std::to_string(i + 1) + ": a blank line must follow the WEBVTT line");
        i++;
    }
    while (i < ls.size()) {
        while (i < ls.size() && blank(ls[i])) i++;
        if (i >= ls.size()) break;
        std::size_t first = i;
        std::vector<std::string> block;
        while (i < ls.size() && !blank(ls[i])) block.push_back(ls[i++]);
        const std::string &h = block[0];
        if (h.rfind("NOTE", 0) == 0 && (h.size() == 4 || h[4] == ' ' || h[4] == '\t')) continue;
        if ((h == "STYLE" || h == "REGION") || (h.rfind("STYLE", 0) == 0 && blank(h.substr(5))) || (h.rfind("REGION", 0) == 0 && blank(h.substr(6))))
            continue;
        std::size_t t = 0;
        Cue c;
        if (h.find("-->") == std::string::npos) {  // a cue id first
            if (block.size() < 2 || block[1].find("-->") == std::string::npos)
                throw TrackError("line " + std::to_string(first + 1) + ": expected a time line like 00:00:01.000 --> 00:00:04.000");
            c.id = trim(h).substr(0, 100);
            t = 1;
        }
        auto tm = timing(block[t]);
        if (!tm) throw TrackError("line " + std::to_string(first + t + 1) + ": times must look like 00:01.000 --> 00:04.000");
        c.startMs = tm->start;
        c.endMs = tm->end;
        c.settings = cleanSettings(tm->rest);
        for (std::size_t k = t + 1; k < block.size(); k++) {
            if (block[k].find("-->") != std::string::npos && timing(block[k]))
                throw TrackError("line " + std::to_string(first + k + 1) + ": a blank line must come before the next cue");
            c.text += (k > t + 1 ? "\n" : "") + safeText(block[k]);
        }
        checkCue(c, cues.size() + 1);
        cues.push_back(std::move(c));
        if (cues.size() > maxCues) throw TrackError("more than " + std::to_string(maxCues) + " cues");
    }
    return cues;
}

std::vector<Cue> parseSrt(const std::vector<std::string> &ls, std::size_t maxCues) {
    std::vector<Cue> cues;
    std::size_t i = 0;
    while (i < ls.size()) {
        while (i < ls.size() && blank(ls[i])) i++;
        if (i >= ls.size()) break;
        std::size_t first = i;
        std::vector<std::string> block;
        while (i < ls.size() && !blank(ls[i])) block.push_back(ls[i++]);
        std::size_t t = 0;
        if (block[0].find("-->") == std::string::npos) t = 1;  // the cue number
        if (t >= block.size()) throw TrackError("line " + std::to_string(first + 1) + ": expected a time line like 00:00:01,000 --> 00:00:04,000");
        auto tm = timing(block[t]);
        if (!tm) throw TrackError("line " + std::to_string(first + t + 1) + ": times must look like 00:00:01,000 --> 00:00:04,000 (SubRip) or start with a WEBVTT line");
        Cue c;
        c.startMs = tm->start;
        c.endMs = tm->end;
        for (std::size_t k = t + 1; k < block.size(); k++) c.text += (k > t + 1 ? "\n" : "") + safeText(srtText(block[k]));
        checkCue(c, cues.size() + 1);
        cues.push_back(std::move(c));
        if (cues.size() > maxCues) throw TrackError("more than " + std::to_string(maxCues) + " cues");
    }
    return cues;
}

std::int64_t jsonTime(const express::Json &v, const char *what, std::size_t n) {
    if (v.isNumeric()) {
        double s = v.asDouble();
        if (!std::isfinite(s) || s < 0 || s > 360000) throw TrackError("chapter " + std::to_string(n) + ": " + what + " out of range");
        return static_cast<std::int64_t>(std::llround(s * 1000));
    }
    if (v.isString()) {
        std::string s = v.asString();
        std::optional<std::int64_t> ms;
        if (!s.empty() && s.find(':') == std::string::npos) {  // "90" or "90.5" seconds
            char *end = nullptr;
            double d = std::strtod(s.c_str(), &end);
            if (end && *end == '\0' && std::isfinite(d) && d >= 0 && d <= 360000) ms = static_cast<std::int64_t>(std::llround(d * 1000));
        } else {
            ms = parseStamp(s);
        }
        if (!ms) throw TrackError("chapter " + std::to_string(n) + ": " + what + " must be seconds or like 1:30 / 01:02:03.500");
        return *ms;
    }
    throw TrackError("chapter " + std::to_string(n) + ": " + what + " must be seconds or like 1:30");
}

// sorted, ends filled in, titles checked
std::vector<Cue> finishChapters(std::vector<Cue> cs, const std::vector<bool> &hasEnd, std::int64_t durationMs) {
    std::vector<std::size_t> order(cs.size());
    for (std::size_t i = 0; i < order.size(); i++) order[i] = i;
    std::stable_sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) { return cs[a].startMs < cs[b].startMs; });
    std::vector<Cue> out;
    std::vector<bool> ends;
    for (auto k : order) {
        out.push_back(cs[k]);
        ends.push_back(hasEnd[k]);
    }
    for (std::size_t i = 1; i < out.size(); i++)
        if (out[i].startMs == out[i - 1].startMs) throw TrackError("two chapters start at " + stamp(out[i].startMs));
    for (std::size_t i = 0; i < out.size(); i++) {
        auto &c = out[i];
        if (durationMs > 0 && c.startMs >= durationMs) throw TrackError("chapter \"" + c.text + "\" starts after the end of the file (" + stamp(durationMs) + ")");
        if (!ends[i]) c.endMs = i + 1 < out.size() ? out[i + 1].startMs : durationMs > c.startMs ? durationMs : c.startMs + 1000;
        if (c.endMs <= c.startMs) throw TrackError("chapter \"" + c.text + "\": its end must come after its start");
        if (durationMs > 0 && c.endMs > durationMs) c.endMs = std::max(durationMs, c.startMs + 1);
    }
    return out;
}

void checkTitle(Cue &c, std::size_t n) {
    c.text = plainTitle(c.text);
    c.settings.clear();
    if (c.text.empty()) throw TrackError("chapter " + std::to_string(n) + " has no title");
    if (chars(c.text) > kMaxChapterTitle) throw TrackError("chapter " + std::to_string(n) + ": title over " + std::to_string(kMaxChapterTitle) + " characters");
}

std::string_view withoutBom(std::string_view text) {
    if (text.size() >= 3 && static_cast<unsigned char>(text[0]) == 0xEF && static_cast<unsigned char>(text[1]) == 0xBB &&
        static_cast<unsigned char>(text[2]) == 0xBF)
        text.remove_prefix(3);
    return text;
}

}  // namespace

bool validTrackKind(const std::string &k) { return k == "subtitles" || k == "captions" || k == "chapters"; }

bool validTrackId(const std::string &id) {
    static const std::regex re("^[a-z0-9][a-z0-9_-]{0,31}$");
    return std::regex_match(id, re);
}

bool validLang(const std::string &lang) {
    static const std::regex re("^[A-Za-z]{2,3}(-[A-Za-z0-9]{1,8}){0,3}$");
    return lang.empty() || std::regex_match(lang, re);
}

std::optional<std::int64_t> parseStamp(std::string_view s) {
    // [hh:]mm:ss[.,]mmm  (hours: 1+ digits; minutes / seconds: two digits, below 60; 1..3 decimals)
    static const std::regex re(R"(^(?:([0-9]{1,3}):)?([0-9]{1,2}):([0-9]{2})(?:[.,]([0-9]{1,3}))?$)");
    std::string str(s);
    std::smatch m;
    if (!std::regex_match(str, m, re)) return std::nullopt;
    std::int64_t h = m[1].matched ? std::stoll(m[1].str()) : 0, mi = std::stoll(m[2].str()), sec = std::stoll(m[3].str());
    if (mi > 59 || sec > 59) return std::nullopt;
    std::int64_t ms = 0;
    if (m[4].matched) {
        std::string f = m[4].str();
        while (f.size() < 3) f += '0';
        ms = std::stoll(f);
    }
    return ((h * 60 + mi) * 60 + sec) * 1000 + ms;
}

std::string stamp(std::int64_t ms) {
    if (ms < 0) ms = 0;
    char b[40];
    std::snprintf(b, sizeof b, "%02lld:%02lld:%02lld.%03lld", static_cast<long long>(ms / 3600000), static_cast<long long>(ms / 60000 % 60),
                  static_cast<long long>(ms / 1000 % 60), static_cast<long long>(ms % 1000));
    return b;
}

std::vector<Cue> parseCaptions(std::string_view text, std::size_t maxCues) {
    text = withoutBom(text);
    if (text.size() > kMaxTrackBytes) throw TrackError("a track may be at most " + std::to_string(kMaxTrackBytes / 1024) + " KB");
    if (!utf8(text)) throw TrackError("the text must be UTF-8");
    auto ls = lines(text);
    bool vtt = !ls.empty() && ls[0].rfind("WEBVTT", 0) == 0 && (ls[0].size() == 6 || ls[0][6] == ' ' || ls[0][6] == '\t');
    auto cues = vtt ? parseVtt(ls, maxCues) : parseSrt(ls, maxCues);
    if (cues.empty()) throw TrackError(vtt ? "the WebVTT file has no cues" : "no cues found (send WebVTT starting with WEBVTT, or SubRip)");
    std::stable_sort(cues.begin(), cues.end(), [](const Cue &a, const Cue &b) { return a.startMs < b.startMs; });
    return cues;
}

std::string toVtt(const std::vector<Cue> &cues) {
    std::string out = "WEBVTT\n";
    for (const auto &c : cues) {
        out += "\n";
        if (!c.id.empty() && c.id.find("-->") == std::string::npos) out += c.id + "\n";
        out += stamp(c.startMs) + " --> " + stamp(c.endMs);
        if (!c.settings.empty()) out += " " + c.settings;
        out += "\n";
        std::string t;
        for (auto &l : lines(c.text))
            if (!blank(l)) t += (t.empty() ? "" : "\n") + l;  // an empty line would end the cue
        if (!t.empty()) out += t + "\n";
    }
    return out;
}

std::vector<Cue> chaptersFromText(std::string_view text, std::int64_t durationMs) {
    auto cues = parseCaptions(text, kMaxChapters);
    std::vector<bool> ends(cues.size(), true);
    for (std::size_t i = 0; i < cues.size(); i++) {
        checkTitle(cues[i], i + 1);
        cues[i].id.clear();
    }
    return finishChapters(std::move(cues), ends, durationMs);
}

std::vector<Cue> chaptersFromJson(const express::Json &j, std::int64_t durationMs) {
    const express::Json &list = j.isObject() && j.isMember("chapters") ? j["chapters"] : j;
    if (!list.isArray()) throw TrackError("chapters: send an array like [{\"start\": 0, \"title\": \"Intro\"}]");
    if (list.empty()) throw TrackError("chapters: the list is empty");
    if (list.size() > kMaxChapters) throw TrackError("at most " + std::to_string(kMaxChapters) + " chapters");
    std::vector<Cue> cs;
    std::vector<bool> ends;
    for (::Json::ArrayIndex i = 0; i < list.size(); i++) {
        const auto &e = list[i];
        std::size_t n = i + 1;
        if (!e.isObject()) throw TrackError("chapter " + std::to_string(n) + ": expected {\"start\": ..., \"title\": ...}");
        Cue c;
        if (!e.isMember("start")) throw TrackError("chapter " + std::to_string(n) + ": start is missing");
        c.startMs = jsonTime(e["start"], "start", n);
        bool hasEnd = e.isMember("end") && !e["end"].isNull();
        if (hasEnd) c.endMs = jsonTime(e["end"], "end", n);
        if (!e["title"].isString()) throw TrackError("chapter " + std::to_string(n) + ": title must be text");
        c.text = e["title"].asString();
        if (!utf8(c.text)) throw TrackError("chapter " + std::to_string(n) + ": the title must be UTF-8");
        checkTitle(c, n);
        cs.push_back(std::move(c));
        ends.push_back(hasEnd);
    }
    return finishChapters(std::move(cs), ends, durationMs);
}

express::Json chaptersJson(const std::vector<Cue> &cues) {
    express::Json list(::Json::arrayValue);
    for (const auto &c : cues)
        list.append(express::obj("start", static_cast<double>(c.startMs) / 1000.0, "end", static_cast<double>(c.endMs) / 1000.0, "title", c.text));
    return express::obj("chapters", list);
}

std::optional<TrackRequest> parseTrackRequest(const std::string &transforms) {
    if (transforms.find("fl_subtitles") == std::string::npos && transforms.find("fl_chapters") == std::string::npos) return std::nullopt;
    TrackRequest r;
    bool named = false, format = false;
    if (transforms.find('/') != std::string::npos) throw TrackError("fl_subtitles / fl_chapters take no other components");
    std::size_t i = 0;
    while (i <= transforms.size()) {
        std::size_t j = transforms.find(',', i);
        if (j == std::string::npos) j = transforms.size();
        std::string p = transforms.substr(i, j - i);
        i = j + 1;
        if (p.rfind("fl_subtitles", 0) == 0 && !named) {
            named = true;
            std::string rest = p.substr(12);
            if (!rest.empty()) {
                if (rest[0] != ':' || !validTrackId(rest.substr(1))) throw TrackError("fl_subtitles:<track>: a track name is a-z 0-9 _ - (1-32)");
                r.trackId = rest.substr(1);
            }
        } else if (p == "fl_chapters" && !named) {
            named = true;
            r.chapters = true;
        } else if ((p == "f_vtt" || p == "f_json") && !format) {
            format = true;
            r.format = p.substr(2);
        } else {
            // something that isn't a track option: if fl_subtitles / fl_chapters is only part of a
            // longer word, this is no track request at all
            if (p.find("fl_subtitles") != std::string::npos || p.find("fl_chapters") != std::string::npos)
                throw TrackError("fl_subtitles / fl_chapters go alone (with f_vtt or, for chapters, f_json)");
            throw TrackError("fl_subtitles / fl_chapters take only f_vtt (or f_json for chapters), not " + p);
        }
        if (j == transforms.size()) break;
    }
    if (!named) return std::nullopt;
    if (r.format == "json" && !r.chapters) throw TrackError("f_json is for fl_chapters; subtitles are WebVTT");
    return r;
}

}  // namespace imagepp::video

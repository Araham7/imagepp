/* 0.24.0: text tracks of a video or a sound (video/tracks.hpp), mounted inside /api/v1.

     GET    /images/:id/tracks              (read)   {"id", "tracks": [{id, kind, lang, label, default, cues, url, ...}]}
     GET    /images/:id/tracks/:track       (read)   one track, with its WebVTT ("text"); chapters also as "chapters"
     PUT    /images/:id/tracks/:track       (write)  add or replace:
              JSON {"kind": "subtitles" | "captions" | "chapters", "lang": "en", "label": "English",
                    "default": true, "text": "WEBVTT ..." (or SubRip)}
              chapters may come as {"kind": "chapters", "chapters": [{"start": 0, "title": "Intro"}, ...]}
              or the file itself as the body (Content-Type text/vtt, application/x-subrip or text/plain)
              with ?kind=&lang=&label=&default= in the query
     DELETE /images/:id/tracks/:track       (write)  204

   Only videos and sounds have tracks; at most 20 per file, 512 KB each, one chapters track. They are
   delivered by /img/fl_subtitles:<track>/<id>, /img/fl_chapters/<id> and /img/fl_chapters,f_json/<id>
   (delivery.routes.cc), with the file's own access rules (private -> signed URL).                 */

#include <express/express.hpp>

#include "middlewares/auth.middleware.hpp"
#include "routes/ids.hpp"
#include "routes/routes.hpp"
#include "video/tracks.hpp"

namespace imagepp::routes {

namespace {

using security::Read;
using security::Write;

std::string trackUrl(const std::string &base, const metadata::TrackRecord &t) {
    if (t.kind == "chapters") return base + "/img/fl_chapters/" + t.imageId;
    return base + "/img/fl_subtitles:" + t.trackId + "/" + t.imageId;
}

std::string checkedImage(const express::Req &req) {
    std::string id = req.param("id");
    if (!isImageId(id)) throw express::HttpError(404, "Image not found");
    return id;
}

std::string checkedTrack(const express::Req &req) {
    std::string t = req.param("track");
    if (!video::validTrackId(t)) throw express::HttpError(400, "A track name is a-z, 0-9, _ and - (1-32, like en or hi-sdh)");
    return t;
}

bool truthy(const std::string &v) { return v == "1" || v == "true" || v == "yes"; }

std::string clip(const std::string &s, std::size_t n) { return s.size() > n ? s.substr(0, n) : s; }

}  // namespace

express::Json trackJson(const metadata::TrackRecord &t, const std::string &base) {
    auto j = express::obj("id", t.trackId, "kind", t.kind, "lang", t.lang, "label", t.label, "default", t.isDefault, "cues", t.cues,
                          "url", trackUrl(base, t), "createdAt", static_cast<::Json::Int64>(t.createdAt), "updatedAt",
                          static_cast<::Json::Int64>(t.updatedAt));
    if (t.kind == "chapters") j["jsonUrl"] = base + "/img/fl_chapters,f_json/" + t.imageId;
    return j;
}

express::Json tracksJson(const std::vector<metadata::TrackRecord> &list, const std::string &base) {
    express::Json out(::Json::arrayValue);
    for (const auto &t : list) out.append(trackJson(t, base));
    return out;
}

void trackRoutes(express::Router &r, const Services &services) {
    auto S = services;
    auto meta = services.metadata;

    r.get("/images/:id/tracks", middlewares::need(Read), [meta](express::Req req, express::Res res) -> express::Task<> {
        std::string id = checkedImage(req);
        auto found = co_await express::offload([meta, id]() -> std::optional<std::vector<metadata::TrackRecord>> {
            if (!meta->find(id)) return std::nullopt;
            return meta->listTracks(id);
        });
        if (!found) throw express::HttpError(404, "Image not found");
        res.json(express::obj("id", id, "tracks", tracksJson(*found, deliveryBase(req))));
    });

    r.get("/images/:id/tracks/:track", middlewares::need(Read), [meta](express::Req req, express::Res res) -> express::Task<> {
        std::string id = checkedImage(req), track = checkedTrack(req);
        auto found = co_await express::offload([meta, id, track]() -> std::optional<metadata::TrackRecord> {
            if (!meta->find(id)) throw express::HttpError(404, "Image not found");
            return meta->findTrack(id, track);
        });
        if (!found) throw express::HttpError(404, "There is no track '" + track + "' on this file");
        auto j = trackJson(*found, deliveryBase(req));
        j["text"] = found->body;
        if (found->kind == "chapters") {
            try {
                j["chapters"] = video::chaptersJson(video::parseCaptions(found->body, video::kMaxChapters))["chapters"];
            } catch (const video::TrackError &) {
            }
        }
        res.json(j);
    });

    r.put("/images/:id/tracks/:track", middlewares::need(Write), [meta, S](express::Req req, express::Res res) -> express::Task<> {
        std::string id = checkedImage(req), track = checkedTrack(req);
        metadata::TrackRecord t;
        t.imageId = id;
        t.trackId = track;
        std::string text;
        express::Json chapters;  // null unless JSON chapters came
        bool hasDefault = false;
        if (req.is("json")) {
            const auto &b = req.json();
            if (!b.isObject()) throw express::HttpError(400, "Send JSON like {\"kind\": \"subtitles\", \"lang\": \"en\", \"text\": \"WEBVTT ...\"}");
            auto str = [&](const char *k) -> std::string {
                if (!b.isMember(k) || b[k].isNull()) return "";
                if (!b[k].isString()) throw express::HttpError(400, std::string(k) + " must be text");
                return b[k].asString();
            };
            t.kind = str("kind");
            t.lang = str("lang");
            t.label = str("label");
            if (b.isMember("default")) {
                if (!b["default"].isBool()) throw express::HttpError(400, "default must be true or false");
                t.isDefault = b["default"].asBool();
                hasDefault = true;
            }
            text = str("text");
            if (b.isMember("chapters")) chapters = b["chapters"];
        } else {  // the file itself as the body
            text = req.body();
            t.kind = req.query("kind");
            t.lang = req.query("lang");
            t.label = req.query("label");
            if (!req.query("default").empty()) {
                t.isDefault = truthy(req.query("default"));
                hasDefault = true;
            }
        }
        if (t.kind.empty()) t.kind = !chapters.isNull() || track == "chapters" ? "chapters" : "subtitles";
        if (!video::validTrackKind(t.kind)) throw express::HttpError(400, "kind must be subtitles, captions or chapters");
        if (!video::validLang(t.lang)) throw express::HttpError(400, "lang must be a language tag like en, hi or pt-BR");
        t.label = clip(t.label, 80);
        if (text.empty() && chapters.isNull())
            throw express::HttpError(400, t.kind == "chapters" ? "Send the chapters (\"chapters\": [...] or WebVTT in \"text\")" : "Send the WebVTT or SubRip text");
        if (!chapters.isNull() && t.kind != "chapters") throw express::HttpError(400, "\"chapters\" goes with kind chapters");
        if (text.size() > video::kMaxTrackBytes) throw express::HttpError(413, "A track may be at most 512 KB");

        auto saved = co_await express::offload([meta, t, text, chapters, hasDefault]() mutable -> metadata::TrackRecord {
            auto rec = meta->find(t.imageId);
            if (!rec) throw express::HttpError(404, "Image not found");
            if (!rec->isMedia()) throw express::HttpError(400, "Only videos and sounds have subtitles and chapters");
            auto existing = meta->listTracks(t.imageId);
            bool replacing = false;
            for (const auto &e : existing) {
                if (e.trackId == t.trackId) {
                    replacing = true;
                    if (!hasDefault) t.isDefault = e.isDefault;  // a new text keeps the mark
                } else if (t.kind == "chapters" && e.kind == "chapters")
                    throw express::HttpError(409, "This file has chapters already (track '" + e.trackId + "'): replace or delete that one");
            }
            if (!replacing && static_cast<int>(existing.size()) >= video::kMaxTracks)
                throw express::HttpError(409, "A file may have at most 20 tracks");
            std::vector<video::Cue> cues;
            try {
                if (t.kind == "chapters")
                    cues = chapters.isNull() ? video::chaptersFromText(text, rec->durationMs) : video::chaptersFromJson(chapters, rec->durationMs);
                else
                    cues = video::parseCaptions(text);
            } catch (const video::TrackError &e) {
                throw express::HttpError(400, std::string(t.kind == "chapters" ? "Bad chapters: " : "Bad subtitles: ") + e.what());
            }
            t.body = video::toVtt(cues);
            t.cues = static_cast<int>(cues.size());
            if (t.kind == "chapters") t.isDefault = false;
            // the first subtitle track of a file is its default one, until another is marked
            if (t.kind != "chapters" && !hasDefault && !replacing) {
                bool any = false;
                for (const auto &e : existing) any = any || (e.kind != "chapters" && e.isDefault);
                if (!any) t.isDefault = true;
            }
            meta->upsertTrack(t);
            auto back = meta->findTrack(t.imageId, t.trackId);
            if (!back) throw express::HttpError(500, "The track was not kept");
            return *back;
        });
        audit(S, req, "track.save", id, "{\"track\":\"" + track + "\",\"kind\":\"" + saved.kind + "\",\"cues\":" + std::to_string(saved.cues) + "}");
        res.json(trackJson(saved, deliveryBase(req)));
    });

    r.del("/images/:id/tracks/:track", middlewares::need(Write), [meta, S](express::Req req, express::Res res) -> express::Task<> {
        std::string id = checkedImage(req), track = checkedTrack(req);
        bool removed = co_await express::offload([meta, id, track] {
            if (!meta->find(id)) throw express::HttpError(404, "Image not found");
            return meta->removeTrack(id, track);
        });
        if (!removed) throw express::HttpError(404, "There is no track '" + track + "' on this file");
        audit(S, req, "track.delete", id, "{\"track\":\"" + track + "\"}");
        res.sendStatus(204);
    });
}

}  // namespace imagepp::routes

/* Stage 5: organize images (mounted inside /api/v1).

     PATCH  /api/v1/images/:id   {"folder"?, "tags"?, "context"?, "access"?}       write
     POST   /api/v1/images/bulk  {"ids": [...] | "query": {...}, "folder"?, "addTags"?, "removeTags"?, "access"?,
                                  "delete"?, "dryRun"?}                            write
     GET    /api/v1/images/:id/duplicates                                          read
     GET    /api/v1/folders      ?prefix=avatars                                   read
     POST   /api/v1/folders/move {"from": "old", "to": "new"}                      write
     GET    /api/v1/tags                                                           read
     GET/PUT/DELETE /api/v1/presets[/:name]                                        admin (GET: read)
     GET/PUT/DELETE /api/v1/transforms[/:name]   {"transformation", "allowUnsigned"?}   admin (GET: read)
     GET/PUT/DELETE /api/v1/watermarks[/:name]   {"layer", "folders"?, "tags"?, "all"?, "enabled"?}  admin (GET: read) */
#include <express/express.hpp>

#include <map>
#include <set>

#include "images/organize.hpp"
#include "images/moderation.hpp"
#include "images/presets.hpp"
#include "images/mappings.hpp"
#include "middlewares/auth.middleware.hpp"
#include "routes/ids.hpp"
#include "routes/routes.hpp"
#include "video/vtransform.hpp"

namespace imagepp::routes {

namespace {

std::string checkedImageId(const express::Req &req) {
    std::string id = req.param("id");
    if (!isImageId(id)) throw express::HttpError(404, "Image not found");
    return id;
}

std::string accessValue(const express::Json &v) {
    std::string a = v.isString() ? v.asString() : "";
    if (a != "public" && a != "private") throw std::invalid_argument("access: public or private");
    return a;
}

// {"folder", "recursive", "tag", "anyTag", "format", "kind", "access", "moderation", "q", "ocr"} -> filters (400 on bad input)
metadata::SearchQuery bulkQuery(const express::Json &j) {
    if (!j.isObject()) throw express::HttpError(400, "query: an object like {\"folder\": \"avatars\", \"tag\": [\"old\"]}");
    metadata::SearchQuery q;
    auto tags = [&](const char *k) {
        if (!j.isMember(k)) return std::vector<std::string>{};
        if (j[k].isString()) return images::tagsFromCsv(j[k].asString());
        return images::tagsFromJson(j[k]);
    };
    auto text = [&](const char *k) {
        if (!j.isMember(k)) return std::string();
        if (!j[k].isString()) throw std::invalid_argument(std::string("query.") + k + ": text");
        return j[k].asString();
    };
    static const std::set<std::string> known = {"folder", "recursive", "tag", "anyTag", "format", "kind", "access", "moderation", "q", "ocr"};
    for (const auto &k : j.getMemberNames())
        if (!known.count(k)) throw express::HttpError(400, "query." + k + ": unknown filter (use folder, recursive, tag, anyTag, format, kind, access, moderation, q, ocr)");
    try {
        if (j.isMember("folder")) q.folder = images::normalizeFolder(text("folder"));
        q.recursive = j["recursive"].isBool() && j["recursive"].asBool();
        q.allTags = tags("tag");
        q.anyTags = tags("anyTag");
        q.format = text("format") == "jpg" ? "jpeg" : text("format");
        q.access = text("access");
        if (!q.access.empty() && q.access != "public" && q.access != "private") throw std::invalid_argument("query.access: public or private");
        q.kind = text("kind");
        if (!q.kind.empty() && q.kind != "image" && q.kind != "video" && q.kind != "audio")
            throw std::invalid_argument("query.kind: image, video or audio");
        q.moderation = text("moderation");
        if (!q.moderation.empty() && !images::validStatus(q.moderation))
            throw std::invalid_argument("query.moderation: approved, pending or rejected");
        q.text = text("q");
        if (q.text.size() > 200) throw std::invalid_argument("query.q: at most 200 characters");
        q.ocr = text("ocr");
        if (q.ocr.size() > 200) throw std::invalid_argument("query.ocr: at most 200 characters");
    } catch (const std::invalid_argument &e) {
        throw express::HttpError(400, e.what());
    }
    return q;
}

express::Json namedJson(const metadata::NamedTransformRecord &n) {
    return express::obj("name", n.name, "transformation", n.transformation, "allowUnsigned", n.allowUnsigned, "createdAt",
                        static_cast<int64_t>(n.createdAt), "updatedAt", static_cast<int64_t>(n.updatedAt));
}

}  // namespace

void organizeRoutes(express::Router &r, const Services &services) {
    auto meta = services.metadata;
    auto named = services.named;
    auto eager = services.eager;
    const Services S = services;
    using middlewares::need;
    using security::Admin;
    using security::Read;
    using security::Write;

    // ---- edit one image
    r.patch("/images/:id", need(Write), [meta, S](express::Req req, express::Res res) -> express::Task<> {
        std::string id = checkedImageId(req);
        const auto &b = req.json();
        if (!b.isObject()) throw express::HttpError(400, "Send JSON with folder, tags, context and/or access");
        std::optional<std::string> folder, context, access;
        std::optional<std::vector<std::string>> tags;
        try {
            for (const auto &k : b.getMemberNames())
                if (k != "folder" && k != "tags" && k != "context" && k != "access")
                    throw std::invalid_argument("unknown field '" + k + "' (folder, tags, context, access)");
            if (b.isMember("folder")) {
                if (!b["folder"].isString()) throw std::invalid_argument("folder: text");
                folder = images::normalizeFolder(b["folder"].asString());
            }
            if (b.isMember("tags")) tags = images::tagsFromJson(b["tags"]);
            if (b.isMember("context")) context = images::contextFromJson(b["context"]);
            if (b.isMember("access")) access = accessValue(b["access"]);
        } catch (const std::invalid_argument &e) {
            throw express::HttpError(400, e.what());
        }
        auto rec = co_await express::offload([meta, id, folder, tags, context, access]() -> std::optional<metadata::ImageRecord> {
            if (!meta->find(id)) return std::nullopt;
            if (folder) meta->setFolder(id, *folder);
            if (tags) meta->setTags(id, *tags);
            if (context) meta->setContext(id, *context);
            if (access) meta->setAccess(id, *access);
            return meta->find(id);
        });
        if (!rec) throw express::HttpError(404, "Image not found");
        audit(S, req, "image.update", id, express::stringify(b));
        res.json(imageJson(*rec, req));
    });

    // ---- many images at once
    // ids: up to 100 images by id; query (Stage 9): every image matching filters, up to 1000
    //   {"query": {"folder", "recursive", "tag", "anyTag", "format", "access", "moderation", "q"}}
    // dryRun: only count (and list the first 100 ids); delete: true moves them to the trash
    r.post("/images/bulk", need(Write), [meta, S](express::Req req, express::Res res) -> express::Task<> {
        const auto &b = req.json();
        const char *usage = "Send JSON like {\"ids\": [\"a\", \"b\"], \"folder\": \"avatars\", \"addTags\": [\"x\"]} (1-100 ids) "
                            "or {\"query\": {\"folder\": \"old\", \"tag\": [\"x\"]}, \"addTags\": [\"y\"], \"dryRun\": true} (up to 1000 images)";
        if (!b.isObject() || b.isMember("ids") == b.isMember("query")) throw express::HttpError(400, usage);
        std::vector<std::string> ids;
        std::optional<metadata::SearchQuery> query;
        if (b.isMember("ids")) {
            if (!b["ids"].isArray() || b["ids"].empty() || b["ids"].size() > 100) throw express::HttpError(400, usage);
            for (const auto &v : b["ids"]) {
                if (!v.isString() || !isImageId(v.asString())) throw express::HttpError(400, "ids: image ids");
                ids.push_back(v.asString());
            }
        } else {
            query = bulkQuery(b["query"]);
        }
        bool dryRun = b["dryRun"].isBool() && b["dryRun"].asBool();
        bool trash = b["delete"].isBool() && b["delete"].asBool();
        std::optional<std::string> folder, access;
        std::vector<std::string> add, remove;
        try {
            if (b.isMember("folder")) {
                if (!b["folder"].isString()) throw std::invalid_argument("folder: text");
                folder = images::normalizeFolder(b["folder"].asString());
            }
            if (b.isMember("addTags")) add = images::tagsFromJson(b["addTags"]);
            if (b.isMember("removeTags")) remove = images::tagsFromJson(b["removeTags"]);
            if (b.isMember("access")) access = accessValue(b["access"]);
        } catch (const std::invalid_argument &e) {
            throw express::HttpError(400, e.what());
        }
        bool edits = folder || !add.empty() || !remove.empty() || access;
        if (trash && edits) throw express::HttpError(400, "delete: true can't be combined with folder, tags or access");
        if (!edits && !trash && !dryRun)
            throw express::HttpError(400, "Nothing to do: give folder, addTags, removeTags, access or delete (or dryRun)");

        // ---- which images
        if (query) {
            auto q = *query;
            auto found = co_await express::offload([meta, q]() mutable -> std::optional<std::vector<std::string>> {
                if (meta->countSearch(q) > 1000) return std::nullopt;
                q.limit = 1000;
                q.offset = 0;
                std::vector<std::string> out;
                for (const auto &rec : meta->search(q)) out.push_back(rec.id);
                return out;
            });
            if (!found) throw express::HttpError(400, "More than 1000 images match: narrow the query (or work folder by folder)");
            ids = std::move(*found);
        }
        if (dryRun) {
            auto existing = co_await express::offload([meta, ids] {
                std::vector<std::string> out;
                for (const auto &id : ids)
                    if (meta->find(id)) out.push_back(id);
                return out;
            });
            express::Json first(::Json::arrayValue);
            for (std::size_t i = 0; i < existing.size() && i < 100; i++) first.append(existing[i]);
            res.json(express::obj("dryRun", true, "matched", static_cast<int64_t>(existing.size()), "ids", first));
            co_return;
        }

        // ---- delete: into the trash (or for good when the trash is off)
        if (trash) {
            auto svc = S.images;
            if (!svc) throw express::HttpError(503, "Deleting is not set up on this server");
            auto [removed, missing] = co_await express::offload([svc, ids] {
                std::vector<metadata::ImageRecord> done;
                std::vector<std::string> gone;
                for (const auto &id : ids) {
                    try {
                        done.push_back(svc->remove(id, false));
                    } catch (const express::HttpError &e) {
                        if (e.status() != 404) throw;
                        gone.push_back(id);
                    }
                }
                return std::make_pair(done, gone);
            });
            express::Json m(::Json::arrayValue);
            for (const auto &id : missing) m.append(id);
            audit(S, req, "image.bulk_delete", "", "{\"deleted\":" + std::to_string(removed.size()) + "}");
            if (S.webhooks && svc->trashEnabled())
                for (const auto &rec : removed) S.webhooks->emit("image.deleted", rec, baseUrl(req));
            res.json(express::obj("deleted", static_cast<int64_t>(removed.size()), "missing", m, "trash", svc->trashEnabled()));
            co_return;
        }

        auto [updated, missing] = co_await express::offload([meta, ids, folder, add, remove, access] {
            std::int64_t n = 0;
            std::vector<std::string> gone;
            for (const auto &id : ids) {
                auto cur = meta->find(id);
                if (!cur) {
                    gone.push_back(id);
                    continue;
                }
                if (folder) meta->setFolder(id, *folder);
                if (!add.empty()) {
                    std::set<std::string> all(cur->tags.begin(), cur->tags.end());
                    all.insert(add.begin(), add.end());
                    if (all.size() > 30) throw express::HttpError(400, "image '" + id + "' would have more than 30 tags");
                    meta->addTags(id, add);
                }
                if (!remove.empty()) meta->removeTags(id, remove);
                if (access) meta->setAccess(id, *access);
                n++;
            }
            return std::make_pair(n, gone);
        });
        express::Json m(::Json::arrayValue);
        for (const auto &id : missing) m.append(id);
        audit(S, req, "image.bulk_update", "", "{\"updated\":" + std::to_string(updated) + "}");
        if (S.webhooks) {
            std::set<std::string> gone(missing.begin(), missing.end());
            for (const auto &id : ids)
                if (!gone.count(id))
                    if (auto rec = meta->find(id)) S.webhooks->emit("image.updated", *rec, baseUrl(req));
        }
        express::Json out = express::obj("updated", static_cast<int64_t>(updated), "missing", m);
        if (query) out["matched"] = static_cast<int64_t>(ids.size());
        res.json(out);
    });

    // 0.27.0: pages (limit 100 by default, 500 at most, offset); "count" is still all of them
    r.get("/images/:id/duplicates", need(Read), [meta](express::Req req, express::Res res) -> express::Task<> {
        std::string id = checkedImageId(req);
        int limit = std::clamp(std::atoi(req.query("limit", "100").c_str()), 1, 500);
        int offset = std::max(0, std::atoi(req.query("offset", "0").c_str()));
        struct Found {
            std::vector<metadata::ImageRecord> rows;
            std::int64_t total = 0;
        };
        auto found = co_await express::offload([meta, id, limit, offset]() -> std::optional<Found> {
            auto cur = meta->find(id);
            if (!cur) return std::nullopt;
            Found f;
            f.rows = meta->findByHash(cur->contentHash, limit, offset, id);
            f.total = offset == 0 && std::ssize(f.rows) < limit ? std::ssize(f.rows) : meta->countByHash(cur->contentHash, id);
            return f;
        });
        if (!found) throw express::HttpError(404, "Image not found");
        express::Json list(::Json::arrayValue);
        for (const auto &r : found->rows) list.append(imageJson(r, req));
        res.json(express::obj("id", id, "count", static_cast<int64_t>(found->total), "limit", limit, "offset", offset, "duplicates", list));
    });

    // ---- folders
    r.get("/folders", need(Read), [meta](express::Req req, express::Res res) -> express::Task<> {
        std::string prefix;
        try {
            prefix = images::normalizeFolder(req.query("prefix"));
        } catch (const std::invalid_argument &e) {
            throw express::HttpError(400, e.what());
        }
        auto rows = co_await express::offload([meta] { return meta->folders(); });
        // every level counts: "a/b/c" also makes "a" and "a/b" exist
        std::map<std::string, std::pair<std::int64_t, std::int64_t>> all;  // path -> (direct, total incl. sub-folders)
        for (const auto &f : rows) {
            std::string path = f.path;
            all[path].first += f.images;
            for (;;) {
                all[path].second += f.images;
                if (path.empty()) break;
                auto slash = path.rfind('/');
                path = slash == std::string::npos ? "" : path.substr(0, slash);
            }
        }
        express::Json list(::Json::arrayValue);
        for (const auto &[path, n] : all) {
            if (path.empty()) continue;
            if (!prefix.empty() && path != prefix && path.rfind(prefix + "/", 0) != 0) continue;
            list.append(express::obj("path", path, "images", static_cast<int64_t>(n.first), "total", static_cast<int64_t>(n.second)));
        }
        res.json(express::obj("topLevelImages", static_cast<int64_t>(all.count("") ? all[""].first : 0), "folders", list));
    });

    r.post("/folders/move", need(Write), [meta, S](express::Req req, express::Res res) -> express::Task<> {
        const auto &b = req.json();
        if (!b.isObject() || !b["from"].isString() || !b["to"].isString())
            throw express::HttpError(400, "Send JSON like {\"from\": \"old/place\", \"to\": \"new/place\"}");
        std::string from, to;
        try {
            from = images::normalizeFolder(b["from"].asString());
            to = images::normalizeFolder(b["to"].asString());
        } catch (const std::invalid_argument &e) {
            throw express::HttpError(400, e.what());
        }
        if (from.empty()) throw express::HttpError(400, "from: a folder (the top level can't be moved)");
        if (to == from || to.rfind(from + "/", 0) == 0) throw express::HttpError(400, "to: can't move a folder into itself");
        auto moved = co_await express::offload([meta, from, to] { return meta->moveFolder(from, to); });
        audit(S, req, "folder.move", from, "{\"to\":\"" + to + "\",\"moved\":" + std::to_string(moved) + "}");
        res.json(express::obj("from", from, "to", to, "moved", static_cast<int64_t>(moved)));
    });

    r.get("/tags", need(Read), [meta](express::Req, express::Res res) -> express::Task<> {
        auto rows = co_await express::offload([meta] { return meta->tagCounts(); });
        express::Json list(::Json::arrayValue);
        for (const auto &[t, n] : rows) list.append(express::obj("tag", t, "images", static_cast<int64_t>(n)));
        res.json(express::obj("tags", list));
    });

    // ---- presets
    // a preset is used for pictures and for videos / sounds: a transformation is fine if one of them
    // understands it (sp_hls, so_2 ... are video only; e_sepia is picture only)
    auto checkTx = [eager](const std::string &t) {
        try {
            eager->validate(t);
            return;
        } catch (const std::exception &) {
            if (!video::available()) throw;
            static const video::Probe clip = [] {
                video::Probe p;
                p.kind = "video"; p.format = "mp4"; p.width = 1920; p.height = 1080; p.fps = 30;
                p.durationMs = 3600000; p.videoCodec = "h264"; p.audioCodec = "aac"; p.hasAudio = true;
                return p;
            }();
            static const video::Probe sound = [] {
                video::Probe p;
                p.kind = "audio"; p.format = "mp3"; p.durationMs = 3600000; p.audioCodec = "mp3"; p.hasAudio = true;
                return p;
            }();
            for (const auto *p : {&clip, &sound}) {
                try {
                    video::parseVideoTransform(t, *p, 1 << 20);
                    return;
                } catch (const std::exception &) {
                }
            }
            throw;
        }
    };
    // ---- Stage 8b: upload mappings (GET: read; PUT / DELETE: admin)
    r.get("/mappings", need(Read), [meta](express::Req, express::Res res) -> express::Task<> {
        auto rows = co_await express::offload([meta] { return meta->listMappings(); });
        express::Json list(::Json::arrayValue);
        for (const auto &m : rows) {
            auto j = images::Mapping::fromJson(m.name, express::parseJson(m.settings)).toJson();
            j["createdAt"] = static_cast<int64_t>(m.createdAt);
            j["updatedAt"] = static_cast<int64_t>(m.updatedAt);
            list.append(j);
        }
        res.json(express::obj("mappings", list));
    });
    r.get("/mappings/:name", need(Read), [meta](express::Req req, express::Res res) -> express::Task<> {
        std::string name = req.param("name");
        auto m = co_await express::offload([meta, name] { return meta->findMapping(name); });
        if (!m) throw express::HttpError(404, "Mapping not found");
        res.json(images::Mapping::fromJson(m->name, express::parseJson(m->settings)).toJson());
    });
    r.put("/mappings/:name", need(Admin), [meta, S](express::Req req, express::Res res) -> express::Task<> {
        std::string name = req.param("name");
        images::Mapping m;
        try {
            m = images::Mapping::fromJson(name, req.json());
        } catch (const std::invalid_argument &e) {
            throw express::HttpError(400, e.what());
        }
        auto j = m.toJson();
        j.removeMember("name");
        std::string settings = express::stringify(j);
        co_await express::offload([meta, name, settings] { meta->upsertMapping({name, settings, 0, 0}); });
        audit(S, req, "mapping.save", name, settings);
        res.json(m.toJson());
    });
    r.del("/mappings/:name", need(Admin), [meta, S](express::Req req, express::Res res) -> express::Task<> {
        std::string name = req.param("name");
        bool ok = co_await express::offload([meta, name] { return meta->removeMapping(name); });
        if (!ok) throw express::HttpError(404, "Mapping not found");
        audit(S, req, "mapping.delete", name);
        res.sendStatus(204);  // images fetched before stay
    });

    r.get("/presets", need(Read), [meta](express::Req, express::Res res) -> express::Task<> {
        auto rows = co_await express::offload([meta] { return meta->listPresets(); });
        express::Json list(::Json::arrayValue);
        for (const auto &p : rows) list.append(images::Preset::fromJson(p.name, express::parseJson(p.settings), [](const std::string &) {}).toJson());
        res.json(express::obj("presets", list));
    });
    r.get("/presets/:name", need(Read), [meta](express::Req req, express::Res res) -> express::Task<> {
        std::string name = req.param("name");
        auto p = co_await express::offload([meta, name] { return meta->findPreset(name); });
        if (!p) throw express::HttpError(404, "Preset not found");
        res.json(images::Preset::fromJson(p->name, express::parseJson(p->settings), [](const std::string &) {}).toJson());
    });
    r.put("/presets/:name", need(Admin), [meta, checkTx, S](express::Req req, express::Res res) -> express::Task<> {
        std::string name = req.param("name");
        images::Preset p;
        try {
            p = images::Preset::fromJson(name, req.json(), checkTx);
        } catch (const image::TransformError &e) {
            throw express::HttpError(400, std::string("Bad transformation: ") + e.what());
        } catch (const std::invalid_argument &e) {
            throw express::HttpError(400, e.what());
        }
        auto j = p.toJson();
        j.removeMember("name");
        std::string settings = express::stringify(j);
        co_await express::offload([meta, name, settings] { meta->upsertPreset({name, settings, 0, 0}); });
        audit(S, req, "preset.save", name, settings);
        res.json(p.toJson());
    });
    r.del("/presets/:name", need(Admin), [meta, S](express::Req req, express::Res res) -> express::Task<> {
        std::string name = req.param("name");
        bool ok = co_await express::offload([meta, name] { return meta->removePreset(name); });
        if (!ok) throw express::HttpError(404, "Preset not found");
        audit(S, req, "preset.delete", name);
        res.sendStatus(204);
    });

    // ---- named transformations
    r.get("/transforms", need(Read), [named](express::Req, express::Res res) -> express::Task<> {
        auto rows = co_await express::offload([named] { return named->list(); });
        express::Json list(::Json::arrayValue);
        for (const auto &n : rows) list.append(namedJson(n));
        res.json(express::obj("transforms", list));
    });
    r.put("/transforms/:name", need(Admin), [named, S](express::Req req, express::Res res) -> express::Task<> {
        std::string name = req.param("name");
        const auto &b = req.json();
        if (!b.isObject() || !b["transformation"].isString())
            throw express::HttpError(400, "Send JSON like {\"transformation\": \"w_128,h_128,c_thumb,g_face,r_max\"}");
        std::string tx = b["transformation"].asString();
        bool allow = b.isMember("allowUnsigned") ? b["allowUnsigned"].asBool() : true;
        auto rec = co_await express::offload([named, name, tx, allow] {
            try {
                return named->save(name, tx, allow);
            } catch (const image::TransformError &e) {
                throw express::HttpError(400, std::string("Bad transformation: ") + e.what());
            } catch (const std::invalid_argument &e) {
                throw express::HttpError(400, e.what());
            }
        });
        audit(S, req, "transform.save", name, "{\"transformation\":\"" + tx + "\"}");
        res.json(namedJson(rec));
    });
    r.del("/transforms/:name", need(Admin), [named, S](express::Req req, express::Res res) -> express::Task<> {
        std::string name = req.param("name");
        bool ok = co_await express::offload([named, name] { return named->remove(name); });
        if (!ok) throw express::HttpError(404, "Named transformation not found");
        audit(S, req, "transform.delete", name);
        res.sendStatus(204);
    });

    // ---- automatic watermarks (Stage 10)
    auto wm = services.watermarks;
    r.get("/watermarks", need(Read), [wm](express::Req, express::Res res) -> express::Task<> {
        express::Json list(::Json::arrayValue);
        if (wm)
            for (const auto &w : wm->list()) list.append(w.toJson());
        res.json(express::obj("watermarks", list));
        co_return;
    });
    r.get("/watermarks/:name", need(Read), [wm](express::Req req, express::Res res) -> express::Task<> {
        auto w = wm ? wm->find(req.param("name")) : std::nullopt;
        if (!w) throw express::HttpError(404, "Watermark not found");
        res.json(w->toJson());
        co_return;
    });
    r.put("/watermarks/:name", need(Admin), [wm, S](express::Req req, express::Res res) -> express::Task<> {
        if (!wm) throw express::HttpError(503, "Watermarks are not available");
        std::string name = req.param("name");
        express::Json body = req.json();
        if (!body.isObject())
            throw express::HttpError(400, "Send JSON like {\"layer\": \"l_<logoId>,g_south_east,o_60,w_0.2\", \"folders\": [\"products\"]}");
        auto saved = co_await express::offload([wm, name, body] {
            try {
                return wm->save(name, body);
            } catch (const image::TransformError &e) {
                throw express::HttpError(400, std::string("Bad layer: ") + e.what());
            } catch (const std::invalid_argument &e) {
                throw express::HttpError(400, e.what());
            }
        });
        audit(S, req, "watermark.save", name, saved.settingsJson());
        res.json(saved.toJson());
    });
    r.del("/watermarks/:name", need(Admin), [wm, S](express::Req req, express::Res res) -> express::Task<> {
        std::string name = req.param("name");
        if (!wm) throw express::HttpError(404, "Watermark not found");
        bool ok = co_await express::offload([wm, name] { return wm->remove(name); });
        if (!ok) throw express::HttpError(404, "Watermark not found");
        audit(S, req, "watermark.delete", name);
        res.sendStatus(204);
    });
}

}  // namespace imagepp::routes

/* Stage 10d: AI on the CPU (src/ai/ai.hpp), mounted inside /api/v1.

     GET  /ai                              (read)   which AI features this server has, and its settings
     POST /images/:id/analyze              (write)  {"tasks": ["tags", "ocr", "moderation"], "apply": true}
                                                    -> {"image": {...}, "analysis": {...}}
                                                    tasks: default every one this server has. apply (default
                                                    true): keep the result with the image and add the tags
                                                    (moderation is only reported: approve / reject stay
                                                    with /moderation). apply=false needs only "read".
     POST /images/:id/remove-object        (write)  paint out part of a still image (OpenCV inpainting)
                                                    JSON {"boxes": [[left, top, width, height], ...]}
                                                    (fractions 0..1 of the picture), or multipart with a
                                                    "mask" image (white = remove, any size: it is scaled)
                                                    ?save=true[&ifVersion=N] -> a new version, 200 {image}
                                                    otherwise -> the result itself (a preview, nothing kept)

     POST /images/:id/ai-edit              (write)  the dashboard editor's AI steps, in order, on the
                                                    current version (nothing is kept):
                                                    {"steps": [{"improve": 70}, {"backgroundRemoval": true},
                                                               {"removeObject": {"boxes": [...]}},
                                                               {"removeObject": {"mask": "data:image/png;base64,..."}}],
                                                     "maxSide": 1600}            (maxSide: a smaller preview)
                                                    -> the picture: PNG after backgroundRemoval, else like the
                                                    original (JPEG / WebP / PNG). The editor then saves its
                                                    result with PUT /images/:id?ifVersion=N.

   The URL effects e_improve and e_background_removal are in /img (image/transform.hpp).           */

#include <express/express.hpp>

#include <vipspp/vipspp.hpp>

#include <algorithm>
#include <cmath>

#include <express/crypto.hpp>

#include "ai/ai.hpp"
#include "config/config.hpp"
#include "config/pools.hpp"
#include "image/image_info.hpp"
#include "images/analysis.hpp"
#include "middlewares/auth.middleware.hpp"
#include "routes/ids.hpp"
#include "routes/routes.hpp"

namespace imagepp::routes {

namespace {

using security::Read;
using security::Write;

express::Json aiInfo(const Services &S) {
    const auto &c = config::get();
    auto a = ai::availability();
    std::string mod = c.moderation;
    express::Json missing(::Json::arrayValue);
    for (const auto &m : a.missing) missing.append(m);
    express::Json langs(::Json::arrayValue);
    {
        std::size_t start = 0;
        while (start <= c.ocrLanguages.size()) {
            auto plus = c.ocrLanguages.find('+', start);
            auto l = c.ocrLanguages.substr(start, plus == std::string::npos ? std::string::npos : plus - start);
            if (!l.empty()) langs.append(l);
            if (plus == std::string::npos) break;
            start = plus + 1;
        }
    }
    return express::obj(
        "built", a.built, "modelsDir", a.modelsDir, "missing", missing, "queued",
        static_cast<int64_t>(S.analyzer ? S.analyzer->queued() : 0), "features",
        express::obj("tagging",
                     express::obj("available", a.tagging, "onUpload", c.aiTagging, "minScore", c.aiTagMinScore, "limit", c.aiTagLimit),
                     "ocr", express::obj("available", a.ocr, "onUpload", c.aiOcr, "languages", langs), "moderation",
                     express::obj("available", a.moderation, "auto", mod == "auto", "review", c.aiModerationReview, "reject",
                                  c.aiModerationReject),
                     "backgroundRemoval", express::obj("available", a.backgroundRemoval, "effect", "e_background_removal"),
                     "enhance", express::obj("available", a.enhance, "effect", "e_improve"), "objectRemoval",
                     express::obj("available", a.objectRemoval)));
}

images::AnalysisTasks tasksFrom(const express::Json &b) {
    auto a = ai::availability();
    images::AnalysisTasks t;
    if (!b.isObject() || !b.isMember("tasks") || b["tasks"].isNull()) {
        t.tags = a.tagging;
        t.ocr = a.ocr;
        t.moderation = a.moderation;
        if (!t.any()) throw express::HttpError(501, "This server has no AI model for analysis (see GET /api/v1/ai)");
        return t;
    }
    const auto &list = b["tasks"];
    if (!list.isArray() || list.empty()) throw express::HttpError(400, "tasks: a list of tags, ocr, moderation");
    for (const auto &v : list) {
        std::string n = v.isString() ? v.asString() : "";
        if (n == "tags") t.tags = true;
        else if (n == "ocr") t.ocr = true;
        else if (n == "moderation") t.moderation = true;
        else throw express::HttpError(400, "tasks: tags, ocr or moderation ('" + n + "' is unknown)");
    }
    return t;
}

bool truthy(const std::string &v) { return v == "true" || v == "1" || v == "yes"; }

// the picture back in the original's format (an editor's result replaces the original)
std::string encodeLike(const std::string &png, const std::string &format) {
    auto img = vipspp::Image::load(png);
    if (format == "jpeg") img.jpeg({.quality = 92});
    else if (format == "webp") img.webp({.quality = 92});
    else img.png({.compression = 6});
    return img.toBuffer();
}

// one step of /ai-edit
struct EditStep {
    std::string op;  // improve | backgroundRemoval | removeObject
    int strength = 70;
    std::vector<ai::Box> boxes;
    std::string mask;  // decoded image bytes
};

std::vector<EditStep> stepsFrom(const express::Json &b) {
    if (!b.isObject() || !b["steps"].isArray() || b["steps"].empty())
        throw express::HttpError(400, "Send {\"steps\": [{\"improve\": 70}, {\"backgroundRemoval\": true}, {\"removeObject\": {...}}]}");
    if (b["steps"].size() > 10) throw express::HttpError(400, "at most 10 steps");
    std::vector<EditStep> out;
    for (const auto &s : b["steps"]) {
        if (!s.isObject() || s.size() != 1) throw express::HttpError(400, "each step is one of improve, backgroundRemoval, removeObject");
        EditStep e;
        e.op = s.getMemberNames()[0];
        const auto &v = s[e.op];
        if (e.op == "improve") {
            if (!v.isInt() || v.asInt() < 1 || v.asInt() > 100) throw express::HttpError(400, "improve: a strength 1..100");
            e.strength = v.asInt();
        } else if (e.op == "backgroundRemoval") {
            if (!v.isBool() || !v.asBool()) throw express::HttpError(400, "backgroundRemoval: true");
        } else if (e.op == "removeObject") {
            if (!v.isObject()) throw express::HttpError(400, "removeObject: {\"boxes\": [...]} or {\"mask\": \"data:image/png;base64,...\"}");
            if (v["mask"].isString()) {
                std::string m = v["mask"].asString();
                auto comma = m.find(',');
                if (m.rfind("data:image/", 0) != 0 || comma == std::string::npos || m.find(";base64") > comma)
                    throw express::HttpError(400, "removeObject.mask: a data: URL (data:image/png;base64,...)");
                e.mask = express::crypto::Buffer::from(m.substr(comma + 1), "base64").toString("binary");
                if (e.mask.empty()) throw express::HttpError(400, "removeObject.mask: empty");
            } else if (v["boxes"].isArray()) {
                for (const auto &bx : v["boxes"]) {
                    if (!bx.isArray() || bx.size() != 4) throw express::HttpError(400, "a box is [left, top, width, height]");
                    for (const auto &n : bx)
                        if (!n.isNumeric()) throw express::HttpError(400, "a box is four numbers 0..1");
                    e.boxes.push_back({bx[0].asDouble(), bx[1].asDouble(), bx[2].asDouble(), bx[3].asDouble()});
                }
            } else {
                throw express::HttpError(400, "removeObject: boxes or mask");
            }
        } else {
            throw express::HttpError(400, "unknown step '" + e.op + "' (improve, backgroundRemoval, removeObject)");
        }
        out.push_back(std::move(e));
    }
    return out;
}

}  // namespace

void aiRoutes(express::Router &r, const Services &services) {
    Services S = services;
    auto meta = services.metadata;
    auto store = services.storage;
    const auto &c = config::get();

    r.get("/ai", middlewares::need(Read), [S](express::Req, express::Res res) -> express::Task<> {
        auto info = co_await express::offload([S] { return aiInfo(S); });  // the OCR check opens Tesseract once
        res.json(info);
    });

    r.post("/images/:id/analyze", middlewares::need(Read), [S, meta](express::Req req, express::Res res) -> express::Task<> {
        std::string id = req.param("id");
        if (!isImageId(id)) throw express::HttpError(404, "Image not found");
        const auto &b = req.json();
        if (!b.isNull() && !b.isObject()) throw express::HttpError(400, "Send a JSON object: {\"tasks\": [\"tags\", \"ocr\"]}");
        bool apply = !(b.isObject() && b.isMember("apply") && b["apply"].isBool() && !b["apply"].asBool());
        if (apply && !middlewares::principal(req)->can(Write))
            throw express::HttpError(403, "Keeping the analysis needs the 'write' permission (or send \"apply\": false)");
        if (!S.analyzer) throw express::HttpError(501, "AI analysis is not set up on this server");
        auto tasks = tasksFrom(b);
        auto analyzer = S.analyzer;
        auto out = co_await express::offload(pools::render(), [analyzer, meta, id, tasks, apply] {
            auto rec = meta->find(id);
            if (!rec) throw express::HttpError(404, "Image not found");
            images::AnalysisResult result;
            try {
                result = analyzer->analyzeStored(*rec, tasks);
            } catch (const ai::Unavailable &e) {
                throw express::HttpError(501, e.what());
            } catch (const ai::InputError &e) {
                throw express::HttpError(422, e.what());
            }
            if (apply) {
                auto saved = analyzer->save(id, result, true);
                if (!saved) throw express::HttpError(409, "The image changed while it was analysed; try again");
                rec = saved;
            }
            return std::make_pair(*rec, result);
        });
        if (apply) audit(S, req, "image.analyze", id);
        if (apply && S.webhooks) S.webhooks->emit("image.analyzed", out.first, baseUrl(req));
        res.json(express::obj("image", imageJson(out.first, req), "analysis", images::analysisJson(out.second)));
    });

    r.post("/images/:id/ai-edit", middlewares::need(Write), [meta, store](express::Req req, express::Res res) -> express::Task<> {
        std::string id = req.param("id");
        if (!isImageId(id)) throw express::HttpError(404, "Image not found");
        const auto &b = req.json();
        auto steps = std::make_shared<std::vector<EditStep>>(stepsFrom(b));
        int maxSide = 8000;
        if (b.isMember("maxSide")) {
            if (!b["maxSide"].isInt() || b["maxSide"].asInt() < 64 || b["maxSide"].asInt() > 8000)
                throw express::HttpError(400, "maxSide: 64..8000");
            maxSide = b["maxSide"].asInt();
        }
        struct Out {
            std::string bytes, mime;
            int version = 0;
        };
        auto out = co_await express::offload(pools::render(), [meta, store, id, steps, maxSide] {
            auto rec = meta->find(id);
            if (!rec) throw express::HttpError(404, "Image not found");
            if (rec->isMedia()) throw express::HttpError(415, "AI edits work on pictures, not on videos or sounds");
            if (rec->format == "gif" || rec->format == "pdf" || rec->pages > 1)
                throw express::HttpError(400, "AI editing works on still images (JPEG, PNG, WebP)");
            auto original = store->get(rec->storageKey);
            if (!original) throw express::HttpError(410, "The original file of this image is missing");
            std::string png = images::analysisInput(*original, maxSide);
            bool transparent = false;
            try {
                for (const auto &s : *steps) {
                    if (s.op == "improve") png = ai::improve(png, s.strength);
                    else if (s.op == "backgroundRemoval") png = ai::removeBackground(png), transparent = true;
                    else png = s.mask.empty() ? ai::removeObjects(png, s.boxes) : ai::removeObjects(png, s.mask);
                }
            } catch (const ai::Unavailable &e) {
                throw express::HttpError(501, e.what());
            } catch (const ai::InputError &e) {
                throw express::HttpError(400, e.what());
            }
            Out o;
            o.version = rec->version;
            std::string fmt = transparent ? "png" : (rec->format == "jpeg" || rec->format == "webp" ? rec->format : "png");
            o.bytes = fmt == "png" ? png : encodeLike(png, fmt);
            o.mime = fmt == "jpeg" ? "image/jpeg" : fmt == "webp" ? "image/webp" : "image/png";
            return o;
        });
        res.set("Cache-Control", "no-store");
        res.set("X-Image-Version", std::to_string(out.version));  // the version these steps ran on
        res.type(out.mime).send(out.bytes);
    });

    auto maskUpload = express::upload({.memory = true, .limits = {.fileSize = c.maxUploadSize, .files = 1, .fields = 10}});
    r.post("/images/:id/remove-object", middlewares::need(Write), maskUpload.single("mask"),
           [S, meta, store](express::Req req, express::Res res) -> express::Task<> {
               std::string id = req.param("id");
               if (!isImageId(id)) throw express::HttpError(404, "Image not found");
               // the request: boxes (JSON) or a mask (multipart)
               std::vector<ai::Box> boxes;
               auto mask = std::make_shared<std::string>();
               const auto *mf = express::file(req, "mask");
               const express::Json &fields = express::fields(req);
               auto field = [&](const char *k) -> std::string {
                   return fields.isObject() && fields[k].isString() ? fields[k].asString() : std::string();
               };
               bool save = truthy(req.query("save")) || truthy(field("save"));
               std::string ifv = req.query("ifVersion").empty() ? field("ifVersion") : req.query("ifVersion");
               if (mf) {
                   *mask = mf->buffer;
               } else {
                   const auto &b = req.json();
                   if (!b.isObject() || !b["boxes"].isArray())
                       throw express::HttpError(400, "Send {\"boxes\": [[left, top, width, height], ...]} (fractions 0..1) or a 'mask' image");
                   if (b.isMember("save") && b["save"].isBool()) save = save || b["save"].asBool();
                   if (b.isMember("ifVersion") && b["ifVersion"].isInt()) ifv = std::to_string(b["ifVersion"].asInt());
                   for (const auto &bx : b["boxes"]) {
                       if (!bx.isArray() || bx.size() != 4) throw express::HttpError(400, "a box is [left, top, width, height]");
                       for (const auto &n : bx)
                           if (!n.isNumeric()) throw express::HttpError(400, "a box is four numbers 0..1");
                       boxes.push_back({bx[0].asDouble(), bx[1].asDouble(), bx[2].asDouble(), bx[3].asDouble()});
                   }
               }
               int expect = 0;
               if (!ifv.empty()) {
                   try {
                       std::size_t used = 0;
                       expect = std::stoi(ifv, &used);
                       if (used != ifv.size() || expect < 1) throw std::invalid_argument(ifv);
                   } catch (const std::exception &) {
                       throw express::HttpError(400, "ifVersion: a version number (1, 2, ...)");
                   }
               }

               struct Done {
                   std::string bytes;   // the result in the original's format (save) or a preview
                   std::string mime;
                   metadata::ImageRecord rec;
               };
               auto done = co_await express::offload(pools::render(), [meta, store, id, boxes, mask, save]() {
                   auto rec = meta->find(id);
                   if (!rec) throw express::HttpError(404, "Image not found");
                   if (rec->isMedia()) throw express::HttpError(415, "Object removal works on pictures, not on videos or sounds");
                   if (rec->format == "gif" || rec->format == "pdf" || rec->pages > 1)
                       throw express::HttpError(400, "Object removal works on still images (JPEG, PNG, WebP)");
                   auto original = store->get(rec->storageKey);
                   if (!original) throw express::HttpError(410, "The original file of this image is missing");
                   std::string png;
                   try {
                       std::string input = images::analysisInput(*original, 8000);  // EXIF rotation applied
                       png = mask->empty() ? ai::removeObjects(input, boxes) : ai::removeObjects(input, *mask);
                   } catch (const ai::Unavailable &e) {
                       throw express::HttpError(501, e.what());
                   } catch (const ai::InputError &e) {
                       throw express::HttpError(400, e.what());
                   }
                   Done d;
                   d.rec = *rec;
                   // saved: like the original (JPEG stays JPEG); preview: JPEG originals as JPEG too (smaller)
                   std::string fmt = rec->format == "jpeg" || rec->format == "webp" ? rec->format : "png";
                   d.bytes = encodeLike(png, fmt);
                   d.mime = fmt == "jpeg" ? "image/jpeg" : fmt == "webp" ? "image/webp" : "image/png";
                   (void)save;
                   return d;
               });
               if (!save) {
                   res.set("Cache-Control", "no-store");
                   res.type(done.mime).send(done.bytes);
                   co_return;
               }
               auto info = image::detect(done.bytes);
               if (!info) throw express::HttpError(500, "The result could not be read back");
               auto v = std::make_shared<images::NewVersion>(images::NewVersion{std::move(done.bytes), *info, done.rec.originalName});
               auto rec = co_await replaceImage(S, req, id, v, expect);
               audit(S, req, "image.remove_object", id, "{\"version\":" + std::to_string(rec.version) + "}");
               res.json(imageJson(rec, req));
           });
}

}  // namespace imagepp::routes

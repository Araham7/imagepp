/* /img/<id>: serves the original image.
   An id always means the same bytes (a new upload gets a new id), so browsers and CDNs may cache it
   forever: Cache-Control: public, max-age=31536000, immutable. ETag + If-None-Match -> 304.
   Stage 2 adds transforms: /img/w_200,h_200,c_fill/<id>                                              */
#include "routes/ids.hpp"
#include "routes/routes.hpp"

namespace imagepp::routes {

express::Router delivery(const Services &services) {
    auto store = services.storage;
    auto meta = services.metadata;
    express::Router r;

    r.get("/:id", [store, meta](express::Req req, express::Res res) -> express::Task<> {
        std::string id = req.param("id");
        if (!isImageId(id)) throw express::HttpError(404, "Image not found");

        struct Found {
            metadata::ImageRecord rec;
            std::optional<std::string> path;   // local file: zero-copy sendFile
        };
        auto found = co_await express::offload([store, meta, id]() -> std::optional<Found> {
            auto rec = meta->find(id);
            if (!rec) return std::nullopt;
            return Found{*rec, store->localPath(rec->storageKey)};
        });
        if (!found) throw express::HttpError(404, "Image not found");

        std::string etag = "\"" + id + "\"";
        res.set("ETag", etag);
        res.set("Cache-Control", "public, max-age=31536000, immutable");
        if (req.header("if-none-match") == etag) {
            res.sendStatus(304);
            co_return;
        }
        res.set("Content-Type", found->rec.mime);

        if (found->path) {
            res.sendFile(*found->path);
            co_return;
        }
        // drivers without a local file (S3 later): read the bytes
        auto key = found->rec.storageKey;
        auto bytes = co_await express::offload([store, key] { return store->get(key); });
        if (!bytes) throw express::HttpError(404, "Image not found");
        res.send(std::move(*bytes));
    });

    return r;
}

}  // namespace imagepp::routes

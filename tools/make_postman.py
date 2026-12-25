#!/usr/bin/env python3
# Makes docs/postman/*.json:  python3 tools/make_postman.py docs/postman
import json, uuid, sys
out_dir = sys.argv[1]

def u(path, query=None):
    raw = "{{baseUrl}}" + path
    parts = [p for p in path.strip("/").split("/") if p != ""]
    url = {"raw": raw, "host": ["{{baseUrl}}"], "path": parts}
    if query:
        url["query"] = [{"key": k, "value": v} for k, v in query]
        url["raw"] += "?" + "&".join(f"{k}={v}" for k, v in query)
    return url

def req(name, method, path, query=None, body=None, form=None, desc="", tests=None, auth=None, headers=None, csrf=False, bearer=None, binary=False):
    h = []
    if body is not None:
        h.append({"key": "Content-Type", "value": "application/json"})
    if csrf:
        h.append({"key": "X-CSRF-Token", "value": "{{csrfToken}}"})
    for k, v in (headers or []):
        h.append({"key": k, "value": v})
    r = {"method": method, "header": h, "url": u(path, query), "description": desc}
    if body is not None:
        r["body"] = {"mode": "raw", "raw": json.dumps(body, indent=2), "options": {"raw": {"language": "json"}}}
    if form is not None:
        r["body"] = {"mode": "formdata", "formdata": form}
    if binary:
        r["body"] = {"mode": "file", "file": {"src": ""}}
    if auth == "none":
        r["auth"] = {"type": "noauth"}
    if bearer:
        r["auth"] = {"type": "bearer", "bearer": [{"key": "token", "value": bearer, "type": "string"}]}
    item = {"name": name, "request": r}
    if tests:
        item["event"] = [{"listen": "test", "script": {"type": "text/javascript", "exec": tests}}]
    return item

def folder(name, items, desc="", auth=None):
    f = {"name": name, "description": desc, "item": items}
    if auth == "none":
        f["auth"] = {"type": "noauth"}
    return f

save_image = ["const d = pm.response.json();", "if (d.id) pm.environment.set('imageId', d.id);",
              "pm.test('created', () => pm.expect(pm.response.code).to.be.oneOf([200, 201]));"]
status_ok = lambda codes: [f"pm.test('status {codes}', () => pm.expect(pm.response.code).to.be.oneOf({json.dumps(codes)}));"]

file_field = lambda: {"key": "file", "type": "file", "src": [], "description": "Pick an image file (JPEG, PNG, WebP, GIF)"}

items = []

items.append(folder("00 · Health", [
    req("Server info", "GET", "/", auth="none"),
    req("Health check", "GET", "/health", auth="none", tests=status_ok([200])),
], "Public, no key.", auth="none"))

items.append(folder("01 · Dashboard login (cookie + CSRF)", [
    req("Log in", "POST", "/api/v1/session", body={"key": "{{apiKey}}"}, auth="none",
        desc="Logs in with API_KEY (or an app key with admin / moderate). Postman keeps the ipp_session cookie; the test saves csrfToken for the next requests.",
        tests=["pm.test('201', () => pm.response.to.have.status(201));",
               "const d = pm.response.json();",
               "pm.environment.set('csrfToken', d.csrfToken);",
               "pm.test('csrfToken saved', () => pm.expect(d.csrfToken).to.be.a('string'));"]),
    req("Who am I (session)", "GET", "/api/v1/session", auth="none", tests=status_ok([200])),
    req("Server features + limits", "GET", "/api/v1/system", auth="none"),
    req("Library numbers (stats)", "GET", "/api/v1/stats", auth="none"),
    req("Images with thumbnails (cookie)", "GET", "/api/v1/images", [("thumb", "w_320,h_320,c_fill"), ("limit", "20")], auth="none"),
    req("Change something with the cookie (needs CSRF)", "POST", "/api/v1/transforms/validate", body={"transformation": "w_200,f_webp"}, auth="none", csrf=True,
        desc="Any POST / PUT / PATCH / DELETE with the cookie needs X-CSRF-Token. Without it: 403.", tests=status_ok([200])),
    req("Without CSRF token: 403", "POST", "/api/v1/transforms/validate", body={"transformation": "w_200"}, auth="none", tests=status_ok([403])),
    req("Log out", "DELETE", "/api/v1/session", auth="none", csrf=True, tests=status_ok([204])),
], "Requests in this folder use no key: only the session cookie Postman stored at login.", auth="none"))

items.append(folder("02 · Images", [
    req("Upload", "POST", "/api/v1/upload", form=[file_field(),
        {"key": "folder", "value": "avatars", "type": "text"},
        {"key": "tags", "value": "avatar,staff", "type": "text"},
        {"key": "access", "value": "public", "type": "text", "disabled": True},
        {"key": "context", "value": "alt=Ada|userId=42", "type": "text", "disabled": True},
        {"key": "id", "value": "user-42", "type": "text", "disabled": True},
        {"key": "preset", "value": "signup", "type": "text", "disabled": True},
        {"key": "onDuplicate", "value": "reuse", "type": "text", "disabled": True}],
        desc="multipart/form-data. Saves the new id as {{imageId}}.", tests=save_image),
    req("Upload from a URL", "POST", "/api/v1/upload", form=[{"key": "url", "value": "https://upload.wikimedia.org/wikipedia/commons/a/a9/Example.jpg", "type": "text"}],
        desc="imagepp downloads the picture itself (REMOTE_UPLOAD=true; private addresses are refused).",
        tests=["const d = pm.response.json();", "if (d.id) pm.environment.set('urlImageId', d.id);"]),
    req("List (newest first, thumbnails)", "GET", "/api/v1/images", [("limit", "20"), ("offset", "0"), ("thumb", "w_320,h_320,c_fill")]),
    req("Search", "GET", "/api/v1/search", [("folder", "avatars"), ("recursive", "true"), ("tag", "avatar"), ("format", "png"), ("q", "user"), ("sort", "bytes"), ("order", "desc")]),
    req("One image", "GET", "/api/v1/images/{{imageId}}"),
    req("Edit folder / tags / context", "PATCH", "/api/v1/images/{{imageId}}", body={"folder": "users/42", "tags": ["avatar"], "context": {"alt": "Ada L."}}),
    req("Make private", "POST", "/api/v1/images/{{imageId}}/access", body={"access": "private"},
        desc="Private images are delivered only through signed URLs."),
    req("Make public again", "POST", "/api/v1/images/{{imageId}}/access", body={"access": "public"}),
    req("Rename", "POST", "/api/v1/images/{{imageId}}/rename", body={"id": "user-42-avatar"},
        tests=["const d = pm.response.json();", "if (d.id) pm.environment.set('imageId', d.id);"]),
    req("Replace with a new version", "PUT", "/api/v1/images/{{imageId}}", form=[file_field()],
        tests=["const d = pm.response.json();", "if (d.version) pm.environment.set('imageVersion', String(d.version));"]),
    req("Replace only if still version N (0.17)", "PUT", "/api/v1/images/{{imageId}}", [("ifVersion", "{{imageVersion}}")], form=[file_field()],
        desc="Saves only if {{imageVersion}} is still the current version, else 409 (someone saved another one). Send it twice: the second time is 409.",
        tests=["pm.test('200 or 409', () => pm.expect(pm.response.code).to.be.oneOf([200, 409]));",
               "const d = pm.response.json();", "if (d.version) pm.environment.set('imageVersion', String(d.version));"]),
    req("Duplicates (same bytes)", "GET", "/api/v1/images/{{imageId}}/duplicates"),
    req("Delete (to the trash)", "DELETE", "/api/v1/images/{{imageId}}"),
    req("Restore from the trash", "POST", "/api/v1/images/{{imageId}}/restore"),
]))

items.append(folder("03 · Versions + trash", [
    req("Versions", "GET", "/api/v1/images/{{imageId}}/versions",
        tests=["const d = pm.response.json();", "if (d.current) pm.environment.set('imageVersion', d.current);"]),
    req("Restore version 1", "POST", "/api/v1/images/{{imageId}}/versions/1/restore"),
    req("Delete version 1", "DELETE", "/api/v1/images/{{imageId}}/versions/1"),
    req("Trash", "GET", "/api/v1/trash", [("limit", "20"), ("offset", "0")]),
    req("Empty the trash (admin)", "DELETE", "/api/v1/trash"),
]))

items.append(folder("04 · Folders, tags, bulk", [
    req("Folders", "GET", "/api/v1/folders", [("prefix", "")]),
    req("Move / rename a folder", "POST", "/api/v1/folders/move", body={"from": "users", "to": "members"}),
    req("Tags with counts", "GET", "/api/v1/tags"),
    req("Rename a tag everywhere", "POST", "/api/v1/tags/rename", body={"from": "staff", "to": "team"}),
    req("Remove a tag everywhere", "DELETE", "/api/v1/tags/team"),
    req("Bulk by ids", "POST", "/api/v1/images/bulk", body={"ids": ["{{imageId}}"], "addTags": ["featured"], "folder": "home"}),
    req("Bulk by query: dry run", "POST", "/api/v1/images/bulk", body={"query": {"folder": "avatars", "recursive": True, "tag": ["old"]}, "dryRun": True},
        desc="Counts the matching images (up to 1000) and lists the first 100 ids. Nothing changes."),
    req("Bulk by query: move + tag", "POST", "/api/v1/images/bulk", body={"query": {"folder": "avatars", "tag": ["old"]}, "folder": "archive", "addTags": ["archived"], "removeTags": ["old"]}),
    req("Bulk delete (to the trash)", "POST", "/api/v1/images/bulk", body={"query": {"folder": "archive"}, "delete": True}),
]))

items.append(folder("05 · Presets, named transforms, watermarks", [
    req("Presets", "GET", "/api/v1/presets"),
    req("Save a preset (admin)", "PUT", "/api/v1/presets/signup", body={"folder": "avatars", "tags": ["avatar"], "transformation": "w_1024,h_1024,c_fit", "eager": ["w_64,h_64,c_thumb,g_face"], "onDuplicate": "reuse", "allowedFormats": ["jpeg", "png", "webp"], "maxBytes": 2000000, "unsigned": False}),
    req("One preset", "GET", "/api/v1/presets/signup"),
    req("Delete a preset (admin)", "DELETE", "/api/v1/presets/signup"),
    req("Named transforms", "GET", "/api/v1/transforms"),
    req("Save a named transform (admin)", "PUT", "/api/v1/transforms/avatar", body={"transformation": "w_200,h_200,c_thumb,g_face,r_max", "allowUnsigned": True}),
    req("Validate a transformation", "POST", "/api/v1/transforms/validate", body={"transformation": "w_400,h_300,c_fill/e_sepia"},
        tests=["pm.test('answer', () => pm.expect(pm.response.json()).to.have.property('ok'));"]),
    req("Delete a named transform (admin)", "DELETE", "/api/v1/transforms/avatar"),
    req("Watermarks", "GET", "/api/v1/watermarks"),
    req("Save a watermark (admin)", "PUT", "/api/v1/watermarks/shop", body={"layer": "l_{{imageId}},g_south_east,o_60,w_0.2,x_0.03,y_0.03", "folders": ["products"]},
        desc="The layer image must exist: use your logo's id (here {{imageId}} for the demo)."),
    req("One watermark", "GET", "/api/v1/watermarks/shop"),
    req("Delete a watermark (admin)", "DELETE", "/api/v1/watermarks/shop"),
]))

items.append(folder("06 · Moderation", [
    req("Waiting for approval", "GET", "/api/v1/moderation", [("status", "pending"), ("thumb", "w_320,h_320,c_fill"), ("limit", "20")]),
    req("Approve", "POST", "/api/v1/images/{{imageId}}/approve"),
    req("Reject", "POST", "/api/v1/images/{{imageId}}/reject", body={"reason": "Not a profile photo"}),
    req("Approve / reject many", "POST", "/api/v1/moderation/bulk", body={"ids": ["{{imageId}}"], "action": "approve"}),
]))

items.append(folder("07 · Webhooks (admin)", [
    req("Event names", "GET", "/api/v1/webhooks/events"),
    req("Create", "POST", "/api/v1/webhooks", body={"url": "https://example.com/imagepp-hook", "events": ["image.uploaded", "image.deleted"], "description": "my site"},
        tests=["const d = pm.response.json();", "if (d.id) pm.environment.set('webhookId', d.id);", "pm.test('secret shown once', () => pm.expect(d.secret).to.be.a('string'));"]),
    req("List", "GET", "/api/v1/webhooks"),
    req("One", "GET", "/api/v1/webhooks/{{webhookId}}"),
    req("Change", "PATCH", "/api/v1/webhooks/{{webhookId}}", body={"enabled": False}),
    req("New secret", "POST", "/api/v1/webhooks/{{webhookId}}/rotate"),
    req("Send a test ping", "POST", "/api/v1/webhooks/{{webhookId}}/test"),
    req("Delivery log", "GET", "/api/v1/webhooks/{{webhookId}}/deliveries", [("limit", "20"), ("offset", "0")],
        tests=["const d = pm.response.json();", "const first = (d.deliveries || [])[0];", "if (first) pm.environment.set('deliveryId', first.id);"]),
    req("Redeliver", "POST", "/api/v1/webhooks/deliveries/{{deliveryId}}/redeliver"),
    req("Delete", "DELETE", "/api/v1/webhooks/{{webhookId}}"),
]))

items.append(folder("08 · Apps (keys) + signing", [
    req("This key", "GET", "/api/v1/apps/me"),
    req("Create an app (admin)", "POST", "/api/v1/apps", body={"name": "my-website", "permissions": ["upload", "read"]},
        tests=["const d = pm.response.json();", "if (d.id) { pm.environment.set('appId', d.id); pm.environment.set('appKey', d.id + ':' + d.secret); }"]),
    req("List apps (admin)", "GET", "/api/v1/apps"),
    req("One app (admin)", "GET", "/api/v1/apps/{{appId}}"),
    req("Change permissions (admin)", "PATCH", "/api/v1/apps/{{appId}}", body={"permissions": ["upload", "read", "write"]}),
    req("New secret (admin)", "POST", "/api/v1/apps/{{appId}}/rotate", desc="The old secret and the app's dashboard logins stop working at once.",
        tests=["const d = pm.response.json();", "if (d.secret) pm.environment.set('appKey', d.id + ':' + d.secret);"]),
    req("Signed URL", "POST", "/api/v1/sign/url", body={"id": "{{imageId}}", "transformation": "w_400,f_webp", "expiresIn": 3600},
        desc="Works with an app key, and with the root API_KEY (the server's own signer)."),
    req("Signed upload fields (app key)", "POST", "/api/v1/sign/upload", body={"access": "public"},
        desc="Needs an app key: sent as Bearer {{appKey}} (saved by 'Create an app').", bearer="{{appKey}}"),
    req("Signed replace fields: edit an image from a browser (0.17)", "POST", "/api/v1/sign/upload",
        body={"id": "{{imageId}}", "replace": True, "version": 1},
        desc="Needs an app key with upload + write. POST the returned fields plus 'file' to uploadUrl: it becomes the next version of {{imageId}} (409 if 'version' is no longer current).",
        bearer="{{appKey}}"),
    req("Revoke (admin)", "DELETE", "/api/v1/apps/{{appId}}"),
]))

items.append(folder("09 · Stats, usage, audit, cache", [
    req("Library numbers", "GET", "/api/v1/stats"),
    req("Usage per day + per key (admin)", "GET", "/api/v1/stats/usage", [("days", "30")]),
    req("Server features + limits", "GET", "/api/v1/system"),
    req("Audit log (admin)", "GET", "/api/v1/audit", [("limit", "50"), ("offset", "0"), ("action", ""), ("actor", "")]),
    req("Cache stats", "GET", "/api/v1/cache/stats"),
    req("Clear one image's cache", "DELETE", "/api/v1/images/{{imageId}}/cache"),
    req("Clear the whole cache (admin)", "DELETE", "/api/v1/cache"),
]))

items.append(folder("10 · Live events", [
    req("Where are we (no wait)", "GET", "/api/v1/events", [("format", "json"), ("wait", "0")],
        tests=["const d = pm.response.json();", "pm.environment.set('lastEventId', d.lastId);"]),
    req("Wait for new events (long poll, 25 s)", "GET", "/api/v1/events", [("format", "json"), ("after", "{{lastEventId}}"), ("wait", "25")],
        desc="Upload something in another tab while this waits. Saves the new lastId.",
        tests=["const d = pm.response.json();", "pm.environment.set('lastEventId', d.lastId);"]),
    req("Server-Sent Events", "GET", "/api/v1/events", headers=[("Accept", "text/event-stream"), ("Last-Event-ID", "{{lastEventId}}")],
        desc="What a browser's EventSource gets: 'id / event / data' blocks, or a ping after 25 s."),
]))

items.append(folder("11 · Image delivery (public)", [
    req("Original", "GET", "/img/{{imageId}}", auth="none"),
    req("Resized WebP", "GET", "/img/w_400,h_300,c_fill,f_webp/{{imageId}}", auth="none"),
    req("Avatar (face crop, round)", "GET", "/img/w_200,h_200,c_thumb,g_face,r_max,f_png/{{imageId}}", auth="none"),
    req("Exact version (cached for a year)", "GET", "/img/v{{imageVersion}}/w_400/{{imageId}}", auth="none"),
    req("Initials avatar", "GET", "/img/w_128/initials:Ada%20Lovelace", auth="none"),
    req("Dashboard page", "GET", "/admin/", auth="none"),
], "No key needed (private / pending images need a signed URL).", auth="none"))

items.append(folder("12 · AI (CPU, no outside service)", [
    req("What this server can do", "GET", "/api/v1/ai",
        desc="Which AI features have their model (tools/fetch-models.sh), what is switched on, what is missing."),
    req("Analyse now (tags, text, safety score)", "POST", "/api/v1/images/{{imageId}}/analyze",
        body={"tasks": ["tags", "ocr", "moderation"], "apply": True},
        desc="Runs now and keeps the result with the image (adds the tags). \"apply\": false only reports (read permission is enough). Moderation is only reported here.",
        tests=status_ok([200])),
    req("Search by the text in pictures", "GET", "/api/v1/images", [("ocr", "sale")],
        desc="Images whose OCR text contains the words (AI_OCR=true, or after Analyse)."),
    req("Remove an object (preview)", "POST", "/api/v1/images/{{imageId}}/remove-object",
        body={"boxes": [[0.4, 0.4, 0.2, 0.2]]},
        desc="Boxes are [left, top, width, height] as fractions 0..1. Returns the picture; nothing is kept."),
    req("Remove an object with a mask, save as new version", "POST", "/api/v1/images/{{imageId}}/remove-object",
        form=[{"key": "mask", "type": "file", "src": [], "description": "A PNG: white = remove (any size, it is scaled)"},
              {"key": "save", "value": "true", "type": "text"}, {"key": "ifVersion", "value": "{{imageVersion}}", "type": "text"}],
        desc="Saved as the next version (409 if ifVersion is no longer current).",
        tests=["const d = pm.response.json();", "if (d.version) pm.environment.set('imageVersion', String(d.version));"] + status_ok([200])),
    req("Editor steps (preview)", "POST", "/api/v1/images/{{imageId}}/ai-edit",
        body={"steps": [{"improve": 70}, {"backgroundRemoval": True}], "maxSide": 1200},
        desc="The dashboard editor's AI steps in order; returns the picture (PNG after backgroundRemoval). Nothing is kept."),
    req("Auto-enhance (URL effect)", "GET", "/img/w_800,e_improve/{{imageId}}", auth="none"),
    req("Background removal (URL effect)", "GET", "/img/w_600,e_background_removal,f_png/{{imageId}}", auth="none",
        desc="501 when the server has no background model."),
], "Stage 10d: AI on the CPU. Needs the models (tools/fetch-models.sh); auto-tags / OCR / auto moderation are switched on with AI_TAGGING, AI_OCR, MODERATION=auto."))

save_video = ["const d = pm.response.json();", "if (d.id) pm.environment.set('videoId', d.id);",
              "pm.test('created', () => pm.expect(pm.response.code).to.be.oneOf([200, 201]));"]
items.append(folder("12b · Video and sound (0.19)", [
    req("Upload a video (multipart, up to MAX_UPLOAD_SIZE)", "POST", "/api/v1/upload",
        form=[{"key": "file", "type": "file", "src": [], "description": "MP4 / MOV / WebM / MKV, or a sound: MP3 / M4A / WAV / Ogg / FLAC"},
              {"key": "folder", "value": "videos", "type": "text"}],
        desc="Saves the id as {{videoId}}. The answer has kind, duration (ms) and media (codecs ...).", tests=save_video),
    req("Resumable 1: start (Upload-Length = the file's size in bytes)", "POST", "/api/v1/uploads",
        headers=[("Tus-Resumable", "1.0.0"), ("Upload-Length", "{{uploadLength}}"), ("Upload-Metadata", "filename aG9saWRheS5tcDQ=")],
        desc="tus 1.0. Set uploadLength to the size of the file you will send. Saves the upload's id as {{uploadId}}.",
        tests=["const loc = pm.response.headers.get('Location') || '';", "pm.environment.set('uploadId', loc.split('/').pop());",
               "pm.test('201', () => pm.expect(pm.response.code).to.eql(201));"]),
    req("Resumable 2: send a piece (Body: binary, pick the file)", "PATCH", "/api/v1/uploads/{{uploadId}}",
        headers=[("Tus-Resumable", "1.0.0"), ("Upload-Offset", "0"), ("Content-Type", "application/offset+octet-stream")], binary=True,
        desc="Up to UPLOAD_CHUNK_SIZE per piece; Upload-Offset = bytes already sent. 409 with the server's offset if it does not match.",
        tests=status_ok([204, 409])),
    req("Resumable: how much arrived", "HEAD", "/api/v1/uploads/{{uploadId}}", headers=[("Tus-Resumable", "1.0.0")],
        desc="Upload-Offset (and Upload-Length) headers: go on from there after a dropped connection."),
    req("Resumable 3: finish (like any upload)", "POST", "/api/v1/upload",
        form=[{"key": "upload", "value": "{{uploadId}}", "type": "text"}, {"key": "folder", "value": "videos", "type": "text"},
              {"key": "tags", "value": "big", "type": "text", "disabled": True}],
        desc="Every usual upload field works here (id, folder, tags, access, preset, eager ...).", tests=save_video),
    req("Resumable: give up", "DELETE", "/api/v1/uploads/{{uploadId}}", headers=[("Tus-Resumable", "1.0.0")], tests=status_ok([204, 404])),
    req("Videos only", "GET", "/api/v1/images", [("kind", "video"), ("thumb", "w_320,h_320,c_fill")],
        desc="kind=image | video | audio. Thumbnails of videos are posters, of sounds waveforms."),
    req("Make results ahead (queued)", "POST", "/api/v1/images/{{videoId}}/prepare",
        body={"transformations": ["h_720,c_limit,f_mp4", "sp_hls", "so_2,w_800,f_jpg"]},
        desc="queued (in the job queue), done (already cached), on request (pictures), failed (+ error)."),
    req("Job queue", "GET", "/api/v1/media/jobs"),
    req("The jobs themselves (0.21)", "GET", "/api/v1/media/jobs", [("list", "true")],
        desc="+ jobs: waiting, running (progress) and the last 100 finished, each with its key."),
    req("Run a failed job again (0.21)", "POST", "/api/v1/media/jobs/retry", body={"key": "<key from the list>"},
        desc="202, or 404 when no failed job has this key on this server."),
    req("Take a waiting job out (0.21)", "POST", "/api/v1/media/jobs/cancel", body={"key": "<key from the list>"},
        desc="200, or 409 when it is not waiting (already running or done)."),
    req("Original (Range: first 1 KB)", "GET", "/img/{{videoId}}", auth="none", headers=[("Range", "bytes=0-1023")]),
    req("640 px H.264, 10 s from 0:05", "GET", "/img/w_640,c_limit,so_5,du_10,f_mp4/{{videoId}}", auth="none",
        desc="202 + Retry-After while a long job runs (MEDIA_WAIT); ask again."),
    req("WebM (VP9 + Opus)", "GET", "/img/h_360,f_webm,q_60/{{videoId}}", auth="none"),
    req("Poster at 0:02", "GET", "/img/so_2,w_800,f_jpg/{{videoId}}", auth="none"),
    req("Sound only (MP3)", "GET", "/img/f_mp3,br_128k/{{videoId}}", auth="none"),
    req("Waveform picture", "GET", "/img/fl_waveform,w_800,h_120,co_4f46e5/{{videoId}}", auth="none"),
    req("HLS stream (master playlist)", "GET", "/img/sp_hls/{{videoId}}", auth="none"),
    req("DASH stream (manifest)", "GET", "/img/sp_dash/{{videoId}}", auth="none"),
    req("Logo on the video", "GET", "/img/w_640,f_mp4/l_{{imageId}},g_south_east,w_0.2/{{videoId}}", auth="none"),
    req("Crop around the face (0.22)", "GET", "/img/w_360,h_640,c_fill,g_face,f_mp4/{{videoId}}", auth="none",
        desc="g_face / g_faces / g_auto look at 5 frames of the kept part; one steady crop."),
    req("Timeline pictures (sprite sheet, 0.22)", "GET", "/img/fl_sprite/{{videoId}}", auth="none",
        desc="One sheet, a picture every second (at most 100); layout in the X-Sprite header."),
    req("Timeline pictures WebVTT (0.22)", "GET", "/img/fl_sprite,f_vtt/{{videoId}}", auth="none",
        desc="One cue per picture: …/img/v<n>/fl_sprite/<id>#xywh=x,y,w,h (for hover previews in players)."),
    req("Waveform as data (0.24)", "GET", "/img/fl_waveform,f_json,w_800/{{videoId}}", auth="none",
        desc="BBC audiowaveform JSON (version 2, 8 bits): min / max of 800 parts (w_ 16..4000), for a player's scrub bar."),
    req("Add subtitles (0.24)", "PUT", "/api/v1/images/{{videoId}}/tracks/en",
        body={"kind": "subtitles", "lang": "en", "label": "English", "default": True,
              "text": "WEBVTT\n\n00:00:00.000 --> 00:00:02.000\nHello\n"},
        desc="WebVTT or SubRip (.srt) text, up to 512 KB; kept as clean WebVTT. Or send the file itself as the body (Content-Type text/vtt or application/x-subrip) with ?kind=&lang=&label=&default=.",
        tests=status_ok([200])),
    req("Set chapters (0.24)", "PUT", "/api/v1/images/{{videoId}}/tracks/chapters",
        body={"kind": "chapters", "chapters": [{"start": 0, "title": "Intro"}, {"start": "0:01.5", "title": "The rest"}]},
        desc="start: seconds or 1:30; a missing end is the next start, the last one ends with the file. One chapter list per file.",
        tests=status_ok([200])),
    req("List tracks (0.24)", "GET", "/api/v1/images/{{videoId}}/tracks", tests=status_ok([200])),
    req("One track with its WebVTT (0.24)", "GET", "/api/v1/images/{{videoId}}/tracks/chapters", tests=status_ok([200])),
    req("Subtitles as WebVTT (0.24)", "GET", "/img/fl_subtitles:en/{{videoId}}", auth="none",
        desc="fl_subtitles alone: the file's default track. For <track kind=\"subtitles\" src=...>."),
    req("Chapters as JSON (0.24)", "GET", "/img/fl_chapters,f_json/{{videoId}}", auth="none",
        desc="{\"chapters\": [{start, end, title}]}; /img/fl_chapters/<id> gives WebVTT for <track kind=\"chapters\">."),
    req("Delete a track (0.24)", "DELETE", "/api/v1/images/{{videoId}}/tracks/en", tests=status_ok([204])),
], "Stage 11: needs ffmpeg on the server. Big files go up in pieces (resumable, tus 1.0); slow results come from a job queue."))

items.append(folder("12c · Scale out: CDN + upload mappings (0.20)", [
    req("CDN status", "GET", "/api/v1/cdn", desc="Provider, purges sent / failed, the last error (admin)."),
    req("Purge images at the CDN now", "POST", "/api/v1/cdn/purge", body={"ids": ["{{imageId}}"], "wait": True},
        desc="{\"all\": true} purges the ipp-all tag. Without wait: queued (202)."),
    req("Create / change an upload mapping", "PUT", "/api/v1/mappings/old-site",
        body={"origin": "https://upload.wikimedia.org/wikipedia/commons/", "folder": "old-site"},
        desc="/img/[tx/]@old-site/<path> fetches <origin><path> the first time, then serves it like an upload."),
    req("Upload mappings", "GET", "/api/v1/mappings"),
    req("A picture through the mapping (fetched once)", "GET", "/img/w_400,f_auto/@old-site/a/a9/Example.jpg", auth="none"),
    req("Delete the mapping (fetched pictures stay)", "DELETE", "/api/v1/mappings/old-site"),
    req("Media Library token for an iframe (0.21)", "POST", "/api/v1/embed/token",
        body={"origin": "https://shop.example.com", "ttl": 1800},
        desc="Your server asks this with its key and gives the token to the page (createMediaLibrary({container, getToken}) or <MediaLibrary getToken>). The origin must be in EMBED_ORIGINS (else 403)."),
], "Stage 8b. CDN purges need CDN_PROVIDER; mappings need nothing else."))

items.append(folder("13 · Clean up", [
    req("Delete the demo image for good", "DELETE", "/api/v1/images/{{imageId}}", [("permanent", "true")]),
    req("Delete the URL upload for good", "DELETE", "/api/v1/images/{{urlImageId}}", [("permanent", "true")]),
    req("Delete the video for good", "DELETE", "/api/v1/images/{{videoId}}", [("permanent", "true")]),
], "Removes what the requests above made."))

collection = {
    "info": {
        "_postman_id": str(uuid.uuid5(uuid.NAMESPACE_URL, "github.com/Araham7/imagepp/postman")),
        "name": "imagepp API",
        "description": "Every imagepp route (v0.22.0). Set baseUrl and apiKey in the 'imagepp local' environment.\n\n"
                       "Key requests use the collection's Bearer {{apiKey}}. The dashboard folder logs in once and then uses "
                       "only the ipp_session cookie + X-CSRF-Token: {{csrfToken}} (saved by the login test).",
        "schema": "https://schema.getpostman.com/json/collection/v2.1.0/collection.json",
    },
    "auth": {"type": "bearer", "bearer": [{"key": "token", "value": "{{apiKey}}", "type": "string"}]},
    "item": items,
    "variable": [],
}
env = {
    "id": str(uuid.uuid5(uuid.NAMESPACE_URL, "github.com/Araham7/imagepp/postman-env")),
    "name": "imagepp local",
    "values": [
        {"key": "baseUrl", "value": "http://localhost:4000", "type": "default", "enabled": True},
        {"key": "apiKey", "value": "", "type": "secret", "enabled": True},
        {"key": "appKey", "value": "", "type": "secret", "enabled": True},
        {"key": "csrfToken", "value": "", "type": "secret", "enabled": True},
        {"key": "imageId", "value": "", "type": "default", "enabled": True},
        {"key": "appId", "value": "", "type": "default", "enabled": True},
        {"key": "webhookId", "value": "", "type": "default", "enabled": True},
        {"key": "deliveryId", "value": "", "type": "default", "enabled": True},
        {"key": "lastEventId", "value": "0", "type": "default", "enabled": True},
        {"key": "urlImageId", "value": "", "type": "default", "enabled": True},
        {"key": "imageVersion", "value": "1", "type": "default", "enabled": True},
        {"key": "videoId", "value": "", "type": "default", "enabled": True},
        {"key": "uploadId", "value": "", "type": "default", "enabled": True},
        {"key": "uploadLength", "value": "0", "type": "default", "enabled": True},
    ],
    "_postman_variable_scope": "environment",
}
json.dump(collection, open(f"{out_dir}/imagepp.postman_collection.json", "w"), indent=2)
open(f"{out_dir}/imagepp.postman_collection.json", "a").write("\n")
json.dump(env, open(f"{out_dir}/imagepp.postman_environment.json", "w"), indent=2)
open(f"{out_dir}/imagepp.postman_environment.json", "a").write("\n")
n = sum(len(f["item"]) for f in items)
print("requests:", n)
# one file: the environment's values as collection variables
single = json.loads(json.dumps(collection))
single["variable"] = [{"key": v["key"], "value": v["value"], "type": "string"} for v in env["values"]]
single["info"]["description"] += "\n\nOne file: set baseUrl and apiKey in the collection's Variables tab."
text = json.dumps(single, indent=2).replace("pm.environment.set", "pm.collectionVariables.set")
open(f"{out_dir}/imagepp.postman.json", "w").write(text + "\n")

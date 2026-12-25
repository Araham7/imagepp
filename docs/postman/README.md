# Postman collection

`imagepp.postman_collection.json` has every imagepp route (140 requests in 16 folders);
`imagepp.postman_environment.json` holds the variables.

1. Import both files in Postman (desktop, or the web app at postman.com).
   Or import just `imagepp.postman.json`: the same requests with the variables inside (set
   `baseUrl` and `apiKey` in the collection's Variables tab).
2. Pick the environment **imagepp local** and set `baseUrl` (e.g. `https://img.example.com`) and
   `apiKey` (your `API_KEY`).
3. Run **02 · Images → Upload** first (choose a file in the `file` field): it saves `imageId`, which
   most other requests use.

How the requests authenticate:

- Everything uses the collection's `Authorization: Bearer {{apiKey}}`, except where noted.
- **01 · Dashboard login** shows the dashboard's way: *Log in* stores the `ipp_session` cookie
  (Postman keeps it) and saves `csrfToken`; the requests after it send no key, only the cookie,
  plus `X-CSRF-Token: {{csrfToken}}` when they change something.
- *Signed upload fields* uses the app key saved by *Create an app* (`{{appKey}}`).
- **11 · Image delivery** and **00 · Health** are public.
- **12 · AI** needs the models on the server (`tools/fetch-models.sh`, see the README).

Requests save what the next ones need: `imageId`, `appId` / `appKey`, `webhookId`, `deliveryId`,
`imageVersion`, `lastEventId`. **13 · Clean up** deletes the demo image for good.

The collection can also run from the command line:

```bash
npx newman run imagepp.postman_collection.json -e imagepp.postman_environment.json \
    --env-var baseUrl=http://localhost:4000 --env-var apiKey=$API_KEY
```

(Set a file for the two `file` fields first, or the uploads answer 400.)

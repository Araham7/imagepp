# imagepp dashboard

The app imagepp serves at `/admin`. React 18 in plain JavaScript (no TypeScript), built with Vite.

```bash
npm ci
npm run dev      # http://localhost:5173/admin/ , API proxied to imagepp on :4000
npm run build    # writes ../admin (commit it: imagepp serves those files)
```

| File | |
|------|-|
| `src/api.js` | fetch wrapper: session cookie, `X-CSRF-Token`, errors, uploads with progress |
| `src/session.jsx` | login state, permissions (`can()`), live events (`EventSource` on `/api/v1/events`) |
| `src/ui.jsx` | buttons, dialogs (bottom sheets on phones), toasts, charts, tag input, paging |
| `src/layout.jsx` | sidebar (from 900 px) / bottom tabs + "More" (phones, portrait tablets) |
| `src/pages/*` | one file per page |
| `src/styles.css` | all styles; light + dark through CSS variables |

Rules the server enforces (and the app follows): the cookie is HttpOnly, every change sends the
CSRF token, previews of private or pending images use URLs signed by the server, and the page's
Content-Security-Policy allows scripts, styles and images from the same server only.

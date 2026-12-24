/* imagepp Media Library widget — pick or upload pictures, videos and sounds from another site.

   <script src="https://img.example.com/admin/media-library.js"></script>
   <button id="pick">Choose a picture</button>
   <script>
     const library = imagepp.createMediaLibrary({
       server: 'https://img.example.com',      // where imagepp runs
       multiple: true,                          // pick several (default: one)
       kind: 'image',                           // 'image' | 'video' | 'audio' | '' (anything)
       folder: 'products',                      // start in this folder (and upload into it)
       transformation: 'w_800,c_limit,f_auto',  // each picture also gets a derivedUrl with this
       videoTransformation: 'h_720,f_mp4',      // ... each video (and audioTransformation for sounds)
       onSelect(assets) { console.log(assets); },
       onClose() {},
     });
     document.getElementById('pick').onclick = () => library.open();
   </script>

   The library opens in a popup on the imagepp server, where the user logs in to the dashboard as usual
   (an app key with 'read'; 'upload' to upload). Picks reach only sites listed in EMBED_ORIGINS on the
   server. A page that sends Cross-Origin-Opener-Policy: same-origin cuts the popup off: use
   same-origin-allow-popups there. Each asset: {id, kind, format, width, height, duration, bytes, folder, tags, context, url,
   versionUrl, secureUrl, derivedUrl?, thumbnailUrl}. secureUrl is a signed URL for private files.
   Inline (inside your page, no popup): your server asks POST /api/v1/embed/token {"origin": <your site>}
   with its app key (read; upload to upload) and gives the token to the page:
     imagepp.createMediaLibrary({ server, container: '#library', height: '600px',
       getToken: () => fetch('/my/imagepp-token').then((r) => r.json()).then((d) => d.token),
       onSelect(assets) { ... } }).open();
   The token is a session of 30 minutes (ttl up to 4 h) for that key; the page needs no login.
   Plain JavaScript, no dependencies. */
(function (root) {
  'use strict';

  function createMediaLibrary(options) {
    var o = options || {};
    if (!o.server) throw new Error('imagepp media library: options.server is required');
    var server = String(o.server).replace(/\/+$/, '');
    var serverOrigin = new URL(server).origin;
    var win = null;      // popup window or iframe contentWindow
    var frame = null;    // inline: the iframe
    var timer = null;

    function onMessage(e) {
      if (e.origin !== serverOrigin || !win || e.source !== win) return;
      var d = e.data || {};
      if (d.type === 'imagepp:select' && Array.isArray(d.assets)) {
        if (typeof o.onSelect === 'function') o.onSelect(d.assets);
      } else if (d.type === 'imagepp:close') {
        finish();
      }
    }

    function finish() {
      window.removeEventListener('message', onMessage);
      if (timer) clearInterval(timer);
      timer = null;
      if (frame) {
        if (frame.parentNode) frame.parentNode.removeChild(frame);
        frame = null;
      } else if (win && !win.closed) win.close();
      win = null;
      if (typeof o.onClose === 'function') o.onClose();
    }

    function query(x) {
      var q = new URLSearchParams();
      q.set('origin', window.location.origin);
      if (x.multiple) q.set('multiple', '1');
      if (x.kind) q.set('kind', x.kind);
      if (x.folder) q.set('folder', x.folder);
      if (x.transformation) q.set('transformation', x.transformation);
      if (x.videoTransformation) q.set('videoTransformation', x.videoTransformation);
      if (x.audioTransformation) q.set('audioTransformation', x.audioTransformation);
      if (x.maxFiles) q.set('max', String(x.maxFiles));
      return q;
    }

    // inline: inside `container` (an element or a CSS selector), with a token your server got from
    // POST /api/v1/embed/token ({ origin }) with its app key: getToken() returns it (or a Promise)
    function openInline(x) {
      var container = typeof x.container === 'string' ? document.querySelector(x.container) : x.container;
      if (!container) throw new Error('imagepp media library: container not found');
      if (typeof x.getToken !== 'function') throw new Error('imagepp media library: inline mode needs getToken()');
      return Promise.resolve(x.getToken()).then(function (token) {
        if (!token || typeof token !== 'string') throw new Error('imagepp media library: getToken() gave no token');
        if (frame) finish();
        var q = query(x);
        q.set('mode', 'inline');
        frame = document.createElement('iframe');
        frame.src = server + '/admin/embed?' + q.toString() + '#token=' + encodeURIComponent(token);
        frame.title = 'Media library';
        frame.setAttribute('allow', 'fullscreen');
        frame.style.cssText = 'width:100%;height:' + (x.height || '640px') + ';border:0;border-radius:12px;background:#fff';
        container.appendChild(frame);
        win = frame.contentWindow;
        window.addEventListener('message', onMessage);
      });
    }

    function open(extra) {
      var x = Object.assign({}, o, extra || {});
      if (x.inline || x.container) return openInline(x);
      if (win && !win.closed) {
        win.focus();
        return Promise.resolve();
      }
      var w = Math.min(1100, screen.availWidth - 40);
      var h = Math.min(800, screen.availHeight - 60);
      var left = Math.max(0, (screen.availWidth - w) / 2);
      var top = Math.max(0, (screen.availHeight - h) / 2);
      // no "noopener": the library answers through window.opener
      win = window.open(server + '/admin/embed?' + query(x).toString(), 'imagepp-media-library',
        'popup=yes,width=' + w + ',height=' + h + ',left=' + left + ',top=' + top);
      if (!win) throw new Error('imagepp media library: the popup was blocked (call open() from a click)');
      window.addEventListener('message', onMessage);
      timer = setInterval(function () {
        if (win && win.closed) finish();
      }, 500);
      return Promise.resolve();
    }

    return { open: open, close: finish };
  }

  root.imagepp = root.imagepp || {};
  root.imagepp.createMediaLibrary = createMediaLibrary;
})(typeof window !== 'undefined' ? window : this);

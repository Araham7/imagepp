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
   Plain JavaScript, no dependencies. */
(function (root) {
  'use strict';

  function createMediaLibrary(options) {
    var o = options || {};
    if (!o.server) throw new Error('imagepp media library: options.server is required');
    var server = String(o.server).replace(/\/+$/, '');
    var serverOrigin = new URL(server).origin;
    var popup = null;
    var timer = null;

    function onMessage(e) {
      if (e.origin !== serverOrigin || !popup || e.source !== popup) return;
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
      if (popup && !popup.closed) popup.close();
      popup = null;
      if (typeof o.onClose === 'function') o.onClose();
    }

    function open(extra) {
      var x = Object.assign({}, o, extra || {});
      if (popup && !popup.closed) {
        popup.focus();
        return;
      }
      var q = new URLSearchParams();
      q.set('origin', window.location.origin);
      if (x.multiple) q.set('multiple', '1');
      if (x.kind) q.set('kind', x.kind);
      if (x.folder) q.set('folder', x.folder);
      if (x.transformation) q.set('transformation', x.transformation);
      if (x.videoTransformation) q.set('videoTransformation', x.videoTransformation);
      if (x.audioTransformation) q.set('audioTransformation', x.audioTransformation);
      if (x.maxFiles) q.set('max', String(x.maxFiles));
      var w = Math.min(1100, screen.availWidth - 40);
      var h = Math.min(800, screen.availHeight - 60);
      var left = Math.max(0, (screen.availWidth - w) / 2);
      var top = Math.max(0, (screen.availHeight - h) / 2);
      // no "noopener": the library answers through window.opener
      popup = window.open(server + '/admin/embed?' + q.toString(), 'imagepp-media-library',
        'popup=yes,width=' + w + ',height=' + h + ',left=' + left + ',top=' + top);
      if (!popup) throw new Error('imagepp media library: the popup was blocked (call open() from a click)');
      window.addEventListener('message', onMessage);
      timer = setInterval(function () {
        if (popup && popup.closed) finish();
      }, 500);
    }

    return { open: open, close: finish };
  }

  root.imagepp = root.imagepp || {};
  root.imagepp.createMediaLibrary = createMediaLibrary;
})(typeof window !== 'undefined' ? window : this);

#!/usr/bin/env python3
"""The dashboard's video / audio parts (Stage 11) and the Media Library widget, in a real browser,
on a phone-sized and a laptop-sized screen.

  python3 tests/dashboard_media_e2e.py http://localhost:4720 "$API_KEY" [chrome-path]

The server needs: MASTER_SECRET, MAX_UPLOAD_SIZE=64kb UPLOAD_CHUNK_SIZE=64kb (so clip.mp4 goes up in
pieces) and EMBED_ORIGINS=http://127.0.0.1:<SITE_PORT> (default 4799). The test serves a tiny "other
site" there that uses /admin/media-library.js. SHOTS=<folder> saves screenshots.
"""
import asyncio
import http.server
import json
import os
import sys
import threading
import urllib.request

from playwright.async_api import async_playwright, expect

BASE = sys.argv[1].rstrip('/')
KEY = sys.argv[2]
CHROME = sys.argv[3] if len(sys.argv) > 3 else ('/usr/bin/google-chrome' if os.path.exists('/usr/bin/google-chrome') else None)
SHOTS = os.environ.get('SHOTS')
SITE_PORT = int(os.environ.get('SITE_PORT', '4799'))
SITE = f'http://127.0.0.1:{SITE_PORT}'
FIX = os.path.join(os.path.dirname(os.path.abspath(__file__)), 'fixtures')
passed = 0

SITE_PAGE = """<!doctype html><html><head><meta charset="utf-8"><title>Shop admin</title></head><body>
<h1>Shop admin</h1>
<button id="pick">Choose media</button>
<button id="inline">Library in the page</button>
<div id="lib"></div>
<pre id="out">nothing yet</pre>
<script src="%s/admin/media-library.js"></script>
<script>
  const lib = imagepp.createMediaLibrary({
    server: '%s', multiple: true, transformation: 'w_300,f_webp', videoTransformation: 'w_160,f_mp4',
    onSelect(assets) { document.getElementById('out').textContent = JSON.stringify(assets); },
    onClose() { document.title = 'closed'; },
  });
  document.getElementById('pick').onclick = () => lib.open();
  const inline = imagepp.createMediaLibrary({
    server: '%s', container: '#lib', height: '560px',
    getToken: () => fetch('/token').then((r) => r.json()).then((d) => d.token),
    onSelect(assets) { document.getElementById('out').textContent = JSON.stringify(assets); },
    onClose() { document.title = 'inline closed'; },
  });
  document.getElementById('inline').onclick = () => inline.open();
</script></body></html>"""


def ok(msg):
    global passed
    passed += 1
    print('ok -', msg, flush=True)


def api(method, path, body=None):
    req = urllib.request.Request(BASE + '/api/v1' + path, method=method, data=json.dumps(body).encode() if body is not None else None,
                                 headers={'Authorization': 'Bearer ' + KEY, 'Content-Type': 'application/json'})
    return json.load(urllib.request.urlopen(req))


class Site(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        if self.path == '/token':  # "the site's server": asks imagepp for a widget token with its key
            req = urllib.request.Request(BASE + '/api/v1/embed/token', method='POST', data=json.dumps({'origin': SITE}).encode(),
                                         headers={'Authorization': 'Bearer ' + KEY, 'Content-Type': 'application/json'})
            body = urllib.request.urlopen(req).read()
            self.send_response(200)
            self.send_header('Content-Type', 'application/json')
            self.end_headers()
            self.wfile.write(body)
            return
        body = (SITE_PAGE % (BASE, BASE, BASE)).encode()
        self.send_response(200)
        self.send_header('Content-Type', 'text/html; charset=utf-8')
        self.send_header('Content-Length', str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def log_message(self, *a):
        pass


async def loaded(img):
    for _ in range(200):
        if await img.evaluate('i => i.complete && i.naturalWidth'):
            return
        await asyncio.sleep(0.1)
    raise AssertionError('the picture did not load')


async def shot(page, name):
    if SHOTS:
        await page.screenshot(path=os.path.join(SHOTS, name))


async def run(p, view):
    w, h = view
    phone = w < 900
    tag = 'phone' if phone else 'laptop'
    browser = await p.chromium.launch(executable_path=CHROME, args=['--no-sandbox']) if CHROME else await p.chromium.launch()
    ctx = await browser.new_context(viewport={'width': w, 'height': h}, has_touch=phone, is_mobile=phone)
    page = await ctx.new_page()
    errors = []
    page.on('pageerror', lambda e: errors.append(str(e)))
    await page.goto(BASE + '/admin/')
    await page.fill('input[autocomplete="current-password"]', KEY)
    await page.get_by_role('button', name='Log in').click()
    await expect(page.get_by_role('heading', name='Home')).to_be_visible()

    # ---- Upload: a video bigger than MAX_UPLOAD_SIZE goes up in pieces; a sound in one request
    await page.goto(BASE + '/admin/upload')
    await expect(page.get_by_text('Tap to choose photos or videos')).to_be_visible()
    await page.locator('input[type=file]').set_input_files([os.path.join(FIX, 'clip.mp4'), os.path.join(FIX, 'tone.mp3')])
    items = page.locator('.upload-item')
    await expect(items.locator('a')).to_have_count(2, timeout=60000)
    await expect(page.locator('.upload-item').filter(has_text='0:03')).to_have_count(2)
    ids = await items.locator('a').all_inner_texts()
    vid = next(i for i in ids if api('GET', '/images/' + i)['kind'] == 'video')
    aud = next(i for i in ids if i != vid)
    info = api('GET', '/images/' + vid)
    assert info['originalName'] == 'clip.mp4' and info['bytes'] > 65536, info
    ok(f'{w}px: Upload: the video went up in pieces (resumable), the sound in one go; both 0:03')
    await shot(page, f'media-upload-{tag}.png')
    # 0.24.0: subtitles + chapters on the video (through the API; the sound gets its chapters in the page)
    api('PUT', f'/images/{vid}/tracks/en', {'lang': 'en', 'label': 'English', 'text': 'WEBVTT\n\n00:00.000 --> 00:03.000\nHello from e2e\n'})
    api('PUT', f'/images/{vid}/tracks/chapters', {'kind': 'chapters', 'chapters': [{'start': 0, 'title': 'Start'}, {'start': 1.5, 'title': 'Middle part'}]})
    api('PUT', f'/images/{aud}/tracks/hi', {'lang': 'hi', 'label': 'Hindi', 'text': '1\n00:00:00,000 --> 00:00:03,000\nNamaste e2e\n'})

    # ---- the video's page: a player with its poster; it plays
    await page.goto(f'{BASE}/admin/images/{vid}')
    video = page.locator('.preview video')
    await expect(video).to_be_visible()
    for _ in range(100):
        d = await video.evaluate('v => v.readyState >= 1 ? v.duration : 0')
        if d:
            break
        await page.wait_for_timeout(100)
    assert 2.8 < d < 3.3, d
    assert await video.get_attribute('poster'), 'no poster'
    await expect(page.locator('.kv').filter(has_text='Codecs')).to_contain_text('h264 + aac')
    await expect(page.get_by_role('button', name='Edit image')).to_have_count(0)
    await expect(page.get_by_text('HLS stream (adaptive)')).to_be_visible()
    ok(f'{w}px: video page: player (3 s, poster), codecs, no picture editor, video URL examples')
    await shot(page, f'media-video-{tag}.png')

    # ---- our own player: play, the time moves, keys, the 240p-less clip offers Original + Auto, a size from the
    # server keeps the position; the timeline is a slider
    player = page.locator('[data-testid=video-player]')
    await page.locator('[data-testid=video-big-play]').click()
    for _ in range(60):
        if await video.evaluate('v => !v.paused && v.currentTime > 0.3'):
            break
        await page.wait_for_timeout(100)
    assert await video.evaluate('v => !v.paused'), 'does not play'
    await player.focus()
    await page.keyboard.press('k')
    assert await video.evaluate('v => v.paused'), 'k does not pause'
    await page.keyboard.press('5')
    assert 1.3 < await video.evaluate('v => v.currentTime') < 1.7
    await expect(page.locator('[data-testid=video-time]')).to_contain_text('0:01 / 0:03')
    await page.keyboard.press('m')
    assert await video.evaluate('v => v.muted'), 'm does not mute'
    await page.keyboard.press('m')
    await expect(page.locator('[data-testid=video-bar]')).to_have_attribute('aria-valuemax', '3')
    # 0.24.0: chapters on the timeline + their list, subtitles drawn by the player (c, the CC menu)
    await expect(page.locator('[data-testid=chapter-mark]')).to_have_count(1)
    await player.hover()
    await page.locator('[data-testid=video-chapters]').click()
    await page.locator('[data-testid=chapter-1]').click()
    assert 1.4 < await video.evaluate('v => v.currentTime') < 1.6, 'the chapter list does not jump'
    if not phone:
        await expect(page.locator('[data-testid=video-chapter]')).to_have_text('Middle part')
    await expect(page.locator('[data-testid=video-captions]')).to_have_count(0)
    await player.focus()
    await page.keyboard.press('c')
    await expect(page.locator('[data-testid=video-captions]')).to_have_text('Hello from e2e')
    await player.hover()
    await page.locator('[data-testid=video-cc]').click()
    await page.locator('[data-testid=cc-off]').click()
    await expect(page.locator('[data-testid=video-captions]')).to_have_count(0)
    await page.locator('[data-testid=video-cc]').click()
    await page.locator('[data-testid=cc-en]').click()
    await expect(page.locator('[data-testid=video-captions]')).to_have_text('Hello from e2e')
    await expect(page.locator('[data-testid=track-en]')).to_contain_text('English')
    await expect(page.locator('[data-testid=track-chapters]')).to_be_visible()
    ok(f'{w}px: video: chapter mark + list (jumps to 1.5 s), subtitles with c and the CC menu, the tracks card')
    await shot(page, f'media-tracks-{tag}.png')
    # 0.22.0: the hover picture comes from one sheet of timeline pictures (fl_sprite + its WebVTT)
    bar = page.locator('[data-testid=video-bar]')
    box = await bar.bounding_box()
    sprite = page.locator('[data-testid=video-sprite]')
    for _ in range(100):
        await page.mouse.move(box['x'] + box['width'] * 0.7, box['y'] + box['height'] / 2)
        await page.mouse.move(box['x'] + box['width'] * 0.75, box['y'] + box['height'] / 2)
        if await sprite.count():
            break
        await page.wait_for_timeout(200)
    await expect(sprite).to_be_visible()
    style = await sprite.get_attribute('style')
    assert 'fl_sprite' in style and 'background-position' in style, style
    ok(f'{w}px: hovering the timeline shows a picture from the sprite sheet (no ffmpeg run per position)')
    await player.hover()
    await page.locator('[data-testid=video-quality]').click()
    await expect(page.locator('[data-testid=quality-original]')).to_be_visible()
    await expect(page.locator('[data-testid=quality-auto]')).to_be_visible()
    await page.locator('[data-testid=quality-auto]').click()
    for _ in range(300):
        if await video.evaluate("v => v.readyState >= 2 && v.currentSrc !== '' && !v.currentSrc.endsWith('/" + vid + "')"):
            break
        await page.wait_for_timeout(100)
    assert 1.2 < await video.evaluate('v => v.currentTime') < 1.9, 'the position is lost on a switch'
    ok(f'{w}px: player: play / pause, keys (k, 0-9, m), time, quality menu; Auto (HLS) keeps the position')
    await shot(page, f'media-player-{tag}.png')

    # ---- Video jobs page: the HLS job ran
    await page.goto(f'{BASE}/admin/video-jobs')
    await expect(page.locator('[data-testid=jobs-list]')).to_contain_text('sp_hls')
    await expect(page.locator('.job[data-state=done]').first).to_be_visible()
    await expect(page.locator('[data-testid=jobs-stats]')).to_contain_text('Encoder')
    await expect(page.locator('[data-testid=jobs-stats]')).to_contain_text('CPU')
    await expect(page.locator('[data-testid=jobs-list]')).to_contain_text('made on CPU')
    ok(f'{w}px: Video jobs page lists the HLS job as done, made on the CPU (0.23.0 encoder)')

    # 0.23.0: a GPU encoder that failed, the CPU made it (the server's words: encoder + fallbackFrom)
    async def gpu_jobs(route):
        now = int(__import__('time').time() * 1000)
        await route.fulfill(status=200, content_type='application/json', body=json.dumps({
            'available': True, 'backend': 'memory', 'waiting': 0, 'active': 0, 'failed': 0, 'encoder': 'nvenc',
            'jobs': [{'key': 'derived/x/a.mp4', 'imageId': vid, 'transformation': 'w_320,f_mp4', 'state': 'done', 'error': '',
                      'progress': 100, 'queuedAt': now - 5000, 'startedAt': now - 4000, 'finishedAt': now - 3000, 'encoder': 'nvenc'},
                     {'key': 'derived/x/b.mp4', 'imageId': vid, 'transformation': 'w_480,f_mp4', 'state': 'done', 'error': '',
                      'progress': 100, 'queuedAt': now - 5000, 'startedAt': now - 4000, 'finishedAt': now - 2000, 'encoder': 'cpu',
                      'fallbackFrom': 'nvenc'}]}))
    await page.route('**/api/v1/media/jobs?list=true', gpu_jobs)
    await page.goto(f'{BASE}/admin/video-jobs')
    await expect(page.locator('[data-testid=jobs-stats]')).to_contain_text('NVIDIA GPU')
    await expect(page.locator('[data-testid=jobs-list]')).to_contain_text('made on NVIDIA GPU')
    await expect(page.locator('[data-testid=jobs-list]')).to_contain_text('made on the CPU (nvenc failed)')
    await page.unroute('**/api/v1/media/jobs?list=true')
    ok(f'{w}px: Video jobs page: encoder stat, made on the GPU, CPU after a GPU failure')

    # a running job, in the server's own words (MediaJobs::list says "active"): badge + progress bar
    async def running_job(route):
        now = int(__import__('time').time() * 1000)
        await route.fulfill(status=200, content_type='application/json', body=json.dumps({
            'available': True, 'backend': 'memory', 'waiting': 0, 'active': 1, 'failed': 0,
            'jobs': [{'key': 'derived/x/running.mp4', 'imageId': vid, 'transformation': 'w_640,f_mp4', 'state': 'active',
                      'error': '', 'progress': 40, 'queuedAt': now - 3000, 'startedAt': now - 2000, 'finishedAt': 0}]}))
    await page.route('**/api/v1/media/jobs?list=true', running_job)
    await page.goto(f'{BASE}/admin/video-jobs')
    job = page.locator('.job[data-state=active]')
    await expect(job.locator('.job-progress')).to_be_visible()
    await expect(job).to_contain_text('running')
    await expect(job.locator('.job-meta')).to_contain_text('40%')
    await page.unroute('**/api/v1/media/jobs?list=true')
    ok(f'{w}px: Video jobs page shows a running ("active") job with its progress bar')

    # ---- the sound's page (0.24.0): our audio player, the waveform (data from fl_waveform,f_json) is the scrub bar
    await page.goto(f'{BASE}/admin/images/{aud}')
    ap = page.locator('[data-testid=audio-player]')
    await expect(ap).to_be_visible()
    await expect(page.locator('[data-testid=audio-wave]')).to_have_attribute('data-peaks', 'ready', timeout=30000)
    canvas = page.locator('[data-testid=audio-waveform]')
    assert await canvas.evaluate('c => c.width > 0 && c.height > 0'), 'the waveform is not drawn'
    painted = await canvas.evaluate('c => { const d = c.getContext("2d").getImageData(0, 0, c.width, c.height).data; let n = 0; for (let i = 3; i < d.length; i += 4) if (d[i]) n++; return n; }')
    assert painted > 100, painted
    audio = page.locator('[data-testid=audio-element]')
    for _ in range(100):
        if await audio.evaluate('a => a.readyState >= 1'):
            break
        await page.wait_for_timeout(100)
    wb = await page.locator('[data-testid=audio-wave]').bounding_box()
    await page.mouse.click(wb['x'] + wb['width'] * 0.5, wb['y'] + wb['height'] / 2)
    t = await audio.evaluate('a => a.currentTime')
    assert 1.2 < t < 1.8, t
    await page.locator('[data-testid=audio-play]').click()
    for _ in range(60):
        if await audio.evaluate('a => !a.paused'):
            break
        await page.wait_for_timeout(100)
    assert await audio.evaluate('a => !a.paused'), 'the sound does not play'
    await page.locator('[data-testid=audio-play]').click()
    ok(f'{w}px: sound page: audio player, the waveform drawn from data, a click on it jumps, play / pause')
    # subtitles (SubRip sent through the API) and chapters typed in the page
    await page.locator('[data-testid=audio-cc]').click()
    await page.locator('[data-testid=audio-cc-hi]').click()
    await expect(page.locator('[data-testid=audio-caption]')).to_have_text('Namaste e2e')
    await page.locator('[data-testid=add-chapters]').click()
    await page.locator('[data-testid=chapters-text]').fill('0:00 Pehla\n0:01.5 Doosra')
    await page.locator('[data-testid=chapters-save]').click()
    await expect(page.locator('[data-testid=track-chapters]')).to_be_visible()
    await expect(page.locator('[data-testid=audio-chapters]')).to_be_visible()
    await page.locator('[data-testid=audio-chapters]').click()
    await page.locator('[data-testid=audio-chapter-1]').click()
    await expect(page.locator('[data-testid=audio-time]')).to_contain_text('0:01')
    if not phone:
        await expect(page.locator('[data-testid=audio-chapter]')).to_have_text('Doosra')
    got = api('GET', f'/images/{aud}/tracks/chapters')
    assert [c['title'] for c in got['chapters']] == ['Pehla', 'Doosra'], got
    ok(f'{w}px: sound page: Hindi subtitles under the wave, chapters typed in the page are saved and jump')
    await shot(page, f'media-audio-{tag}.png')

    # ---- Library: kind filter, poster tiles with the length
    await page.goto(f'{BASE}/admin/library?kind=video')
    tile = page.locator('.tile').filter(has_text=vid)
    await expect(tile).to_be_visible()
    await expect(page.locator('.tile').filter(has_text=aud)).to_have_count(0)
    await expect(tile.locator('.tile-badges')).to_contain_text('0:03')
    thumb = tile.locator('img').first
    await loaded(thumb)
    await expect(page.locator('[data-testid=filter-kind]')).to_have_value('video')
    ok(f'{w}px: Library: "videos" filter, the tile shows a poster and 0:03')
    await shot(page, f'media-library-{tag}.png')

    # ---- Settings
    await page.goto(f'{BASE}/admin/settings')
    await expect(page.locator('.kv').filter(has_text='Resumable uploads')).to_contain_text('64')
    ok(f'{w}px: Settings shows video / sound limits')

    # ---- Media Library widget on another site (another origin): pick a video and a picture
    site = await ctx.new_page()
    await site.goto(SITE)
    async with site.expect_popup() as pop:
        await site.click('#pick')
    lib = await pop.value
    await expect(lib.locator('[data-testid=embed-search]')).to_be_visible(timeout=20000)
    await lib.fill('[data-testid=embed-search]', vid)
    await lib.locator('.tile').filter(has_text=vid).click()
    await lib.fill('[data-testid=embed-search]', 'pic-e2e')
    await lib.locator('.tile').filter(has_text='pic-e2e').click()
    await shot(lib, f'media-widget-{tag}.png')
    await lib.locator('[data-testid=embed-insert]').click()
    await expect(site.locator('#out')).not_to_have_text('nothing yet', timeout=20000)
    assets = json.loads(await site.locator('#out').inner_text())
    assert [a['id'] for a in assets] == [vid, 'pic-e2e'], assets
    v, pic = assets
    assert v['kind'] == 'video' and v['duration'] == 3000 and '/w_160,f_mp4/' in v['derivedUrl'], v
    # 0.24.0: the site gets the subtitles, the chapters and the waveform data too
    assert [t['lang'] for t in v['subtitles']] == ['en'] and v['subtitles'][0]['default'] is True, v
    assert urllib.request.urlopen(v['subtitles'][0]['url']).read().startswith(b'WEBVTT'), v
    assert json.load(urllib.request.urlopen(v['chaptersJsonUrl']))['chapters'][1]['title'] == 'Middle part', v
    assert '/fl_waveform,f_json/' in v['waveformUrl'], v
    assert pic['kind'] == 'image' and '/s--' in pic['secureUrl'] and '/w_300,f_webp/' in pic['derivedUrl'], pic  # private: signed
    for u in (v['derivedUrl'], pic['secureUrl'], pic['derivedUrl']):
        assert urllib.request.urlopen(u).status == 200, u
    await expect(site).to_have_title('closed')
    ok(f'{w}px: widget: picked a video + a private picture on another site; the URLs work (private ones signed)')

    # inline: the library inside the site's page (an iframe with a token, no popup, no login)
    await site.goto(SITE)
    await site.click('#inline')
    fr = site.frame_locator('#lib iframe')
    await expect(fr.locator('[data-testid=embed-search]')).to_be_visible(timeout=20000)
    await fr.locator('[data-testid=embed-search]').fill('pic-e2e')
    await fr.locator('.tile').filter(has_text='pic-e2e').click()
    await shot(site, f'media-widget-inline-{tag}.png')
    await fr.locator('[data-testid=embed-insert]').click()
    await expect(site.locator('#out')).to_contain_text('pic-e2e', timeout=20000)
    await expect(site.locator('#lib iframe')).to_have_count(0)
    await expect(site).to_have_title('inline closed')
    ok(f'{w}px: widget inline: inside the page with a token from the site\'s server, picks come back, then it closes')

    # a site that is not in EMBED_ORIGINS gets nothing
    bad = await ctx.new_page()
    await bad.goto(f'{BASE}/admin/embed?origin=https%3A%2F%2Fevil.example')
    await expect(bad.get_by_text('This site may not use the media library')).to_be_visible()
    ok(f'{w}px: widget: an origin not in EMBED_ORIGINS is refused')

    assert not errors, errors
    await browser.close()


async def main():
    srv = http.server.ThreadingHTTPServer(('127.0.0.1', SITE_PORT), Site)
    threading.Thread(target=srv.serve_forever, daemon=True).start()
    # a private picture for the widget (uploaded with the key)
    import uuid
    bd = uuid.uuid4().hex
    data = open(os.path.join(FIX, 'logo.png'), 'rb').read()
    body = (f'--{bd}\r\nContent-Disposition: form-data; name="id"\r\n\r\npic-e2e\r\n--{bd}\r\nContent-Disposition: form-data; name="access"\r\n\r\nprivate\r\n'
            f'--{bd}\r\nContent-Disposition: form-data; name="onDuplicate"\r\n\r\nallow\r\n'
            f'--{bd}\r\nContent-Disposition: form-data; name="file"; filename="logo.png"\r\nContent-Type: image/png\r\n\r\n').encode() + data + f'\r\n--{bd}--\r\n'.encode()
    urllib.request.urlopen(urllib.request.Request(BASE + '/api/v1/upload', data=body, method='POST',
                                                  headers={'Authorization': 'Bearer ' + KEY, 'Content-Type': 'multipart/form-data; boundary=' + bd}))
    async with async_playwright() as p:
        for view in ((390, 844), (1366, 900)):
            await run(p, view)
    srv.shutdown()
    print(f'dashboard media: {passed} checks passed')


asyncio.run(main())

#!/usr/bin/env python3
"""The dashboard's Upload mappings and CDN pages (Stage 8b) in a real browser, phone + laptop.

  python3 tests/dashboard_scale_e2e.py http://localhost:4730 "$API_KEY" [chrome-path]

The server needs CDN_PROVIDER=webhook CDN_PURGE_URL=http://127.0.0.1:<SIDE_PORT>/purge
CDN_API_TOKEN=<16+ chars> (SIDE_PORT default 4798). This test serves that URL and an old site
(/media/...) on SIDE_PORT. SHOTS=<folder> saves screenshots.
"""
import asyncio
import http.server
import json
import os
import sys
import threading

from playwright.async_api import async_playwright, expect

BASE = sys.argv[1].rstrip('/')
KEY = sys.argv[2]
CHROME = sys.argv[3] if len(sys.argv) > 3 else ('/usr/bin/google-chrome' if os.path.exists('/usr/bin/google-chrome') else None)
SHOTS = os.environ.get('SHOTS')
SIDE_PORT = int(os.environ.get('SIDE_PORT', '4798'))
FIX = os.path.join(os.path.dirname(os.path.abspath(__file__)), 'fixtures')
purges = []
passed = 0


def ok(msg):
    global passed
    passed += 1
    print('ok -', msg, flush=True)


class Side(http.server.BaseHTTPRequestHandler):
    def do_POST(self):
        n = int(self.headers.get('Content-Length') or 0)
        purges.append(json.loads(self.rfile.read(n)))
        self.send_response(200)
        self.end_headers()
        self.wfile.write(b'{}')

    def do_GET(self):
        if self.path == '/media/shop/scene.jpg':
            body = open(os.path.join(FIX, 'scene.jpg'), 'rb').read()
            self.send_response(200)
            self.send_header('Content-Type', 'image/jpeg')
            self.send_header('Content-Length', str(len(body)))
            self.end_headers()
            self.wfile.write(body)
            return
        self.send_response(404)
        self.end_headers()

    def log_message(self, *a):
        pass


async def shot(page, name):
    if SHOTS:
        await page.screenshot(path=os.path.join(SHOTS, name))


async def run(p, view):
    w, h = view
    phone = w < 900
    tag = 'phone' if phone else 'laptop'
    name = 'old-' + tag
    browser = await p.chromium.launch(executable_path=CHROME, args=['--no-sandbox']) if CHROME else await p.chromium.launch()
    ctx = await browser.new_context(viewport={'width': w, 'height': h}, has_touch=phone, is_mobile=phone)
    page = await ctx.new_page()
    errors = []
    page.on('pageerror', lambda e: errors.append(str(e)))
    await page.goto(BASE + '/admin/')
    await page.fill('input[autocomplete="current-password"]', KEY)
    await page.get_by_role('button', name='Log in').click()
    await expect(page.get_by_role('heading', name='Home')).to_be_visible()

    async def go(label):
        if phone:
            await page.locator('.tabbar').get_by_role('button', name='More').click()
            await page.locator('.sheet-menu').get_by_role('link', name=label).click()
        else:
            await page.locator('.sidebar').get_by_role('link', name=label).click()

    # ---- Upload mappings: create, try a path, see it in the library, delete
    await go('Upload mappings')
    await expect(page.get_by_role('heading', name='Upload mappings')).to_be_visible()
    await page.locator('[data-testid=mapping-new]').click()
    await page.fill('[data-testid=mapping-name]', name)
    await page.fill('[data-testid=mapping-origin]', f'http://127.0.0.1:{SIDE_PORT}/media/')
    await page.get_by_text('The origin is on a private / local network').click()
    await page.locator('[data-testid=mapping-save]').click()
    card = page.locator('.card').filter(has_text='@' + name)
    await expect(card).to_be_visible()
    await expect(card).to_contain_text(f'http://127.0.0.1:{SIDE_PORT}/media/')
    ok(f'{w}px: mappings: a new mapping from the dialog')
    await card.locator(f'[data-testid=try-{name}]').fill('shop/scene.jpg')
    await card.get_by_role('button', name='Fetch').click()
    img = card.locator('[data-testid=try-preview]')
    await expect(img).to_be_visible()
    for _ in range(100):
        if await img.evaluate('i => i.complete && i.naturalWidth'):
            break
        await asyncio.sleep(0.1)
    assert await img.evaluate('i => i.naturalWidth') > 0
    ok(f'{w}px: mappings: "Try a path" fetches the picture from the old site and shows it')
    await shot(page, f'scale-mappings-{tag}.png')
    await card.get_by_role('link', name=name).click()
    await expect(page.locator('.tile')).to_have_count(1)
    ok(f'{w}px: mappings: the folder link opens the library with the fetched picture')
    await go('Upload mappings')
    await page.get_by_role('button', name='Delete ' + name).click()
    await page.get_by_role('dialog').get_by_role('button', name='Delete').click()
    await expect(page.locator('.card').filter(has_text='@' + name)).to_have_count(0)
    ok(f'{w}px: mappings: delete (with a confirm)')

    # ---- CDN: status, purge some ids, purge everything
    await go('CDN')
    await expect(page.locator('[data-testid=cdn-status]')).to_contain_text('Webhook')
    await expect(page.locator('[data-testid=cdn-status]')).to_contain_text('Cache-Tag + Surrogate-Key')
    before = len(purges)
    await page.fill('[data-testid=cdn-ids]', 'abc123, def456')
    await page.locator('[data-testid=cdn-purge]').click()
    await expect(page.locator('.toast').filter(has_text='2 image(s) purged')).to_be_visible()
    assert len(purges) > before and sorted(purges[-1]['ids']) == ['abc123', 'def456'], purges[-1:]
    ok(f'{w}px: CDN: status, "Purge these" reaches the CDN')
    await page.locator('[data-testid=cdn-purge-all]').click()
    await page.get_by_role('dialog').get_by_role('button', name='Purge all').click()
    await expect(page.locator('.toast').filter(has_text='Everything purged')).to_be_visible()
    assert purges[-1]['all'] is True
    await expect(page.locator('.stat').filter(has_text='Purges sent')).not_to_contain_text(' 0')
    ok(f'{w}px: CDN: "Purge everything" after a confirm; the numbers update')
    await shot(page, f'scale-cdn-{tag}.png')

    assert not errors, errors
    await browser.close()


async def main():
    srv = http.server.ThreadingHTTPServer(('127.0.0.1', SIDE_PORT), Side)
    threading.Thread(target=srv.serve_forever, daemon=True).start()
    async with async_playwright() as p:
        for view in ((390, 844), (1366, 900)):
            await run(p, view)
    srv.shutdown()
    print(f'dashboard scale: {passed} checks passed')


asyncio.run(main())

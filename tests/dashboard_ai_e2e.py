#!/usr/bin/env python3
"""The dashboard's AI parts (Stage 10d) in a real browser, on a phone-sized and a laptop-sized screen.

  python3 tests/dashboard_ai_e2e.py http://localhost:4000 "$API_KEY" [chrome-path]

The server needs the models and: MASTER_SECRET, AI_TAGGING=true AI_OCR=true MODERATION=auto
MODERATION_FOLDERS=ugc AI_MODERATION_REVIEW=0.002 AI_MODERATION_REJECT=0.0105 (tiny thresholds so the
safe test pictures give every outcome). SHOTS=<folder> saves screenshots.
"""
import asyncio
import json
import os
import sys
import urllib.request
import uuid

from playwright.async_api import async_playwright, expect

BASE = sys.argv[1].rstrip('/')
KEY = sys.argv[2]
CHROME = sys.argv[3] if len(sys.argv) > 3 else ('/usr/bin/google-chrome' if os.path.exists('/usr/bin/google-chrome') else None)
SHOTS = os.environ.get('SHOTS')
FIX = os.path.join(os.path.dirname(os.path.abspath(__file__)), 'fixtures')
passed = 0


def ok(msg):
    global passed
    passed += 1
    print('ok -', msg, flush=True)


def api(method, path, body=None):
    req = urllib.request.Request(BASE + '/api/v1' + path, method=method, data=json.dumps(body).encode() if body is not None else None,
                                 headers={'Authorization': 'Bearer ' + KEY, 'Content-Type': 'application/json'})
    return json.load(urllib.request.urlopen(req))


def upload(name, **fields):
    boundary = uuid.uuid4().hex
    parts = []
    for k, v in fields.items():
        parts.append(f'--{boundary}\r\nContent-Disposition: form-data; name="{k}"\r\n\r\n{v}\r\n'.encode())
    data = open(os.path.join(FIX, name), 'rb').read()
    parts.append(f'--{boundary}\r\nContent-Disposition: form-data; name="file"; filename="{name}"\r\nContent-Type: application/octet-stream\r\n\r\n'.encode() + data + b'\r\n')
    parts.append(f'--{boundary}--\r\n'.encode())
    req = urllib.request.Request(BASE + '/api/v1/upload', data=b''.join(parts), method='POST',
                                 headers={'Authorization': 'Bearer ' + KEY, 'Content-Type': 'multipart/form-data; boundary=' + boundary})
    return json.load(urllib.request.urlopen(req))


async def toast(page, text):
    await expect(page.locator('.toast').filter(has_text=text).first).to_be_visible(timeout=20000)


async def shot(page, name):
    if SHOTS:
        await page.screenshot(path=os.path.join(SHOTS, name))


async def drawn(page):
    c = page.locator('[data-testid=editor-canvas]')
    await expect(c).to_be_visible(timeout=10000)
    for _ in range(100):
        if await c.evaluate('el => el.width !== 300 || el.height !== 150'):
            return c
        await page.wait_for_timeout(100)
    raise AssertionError('the editor did not draw the image')


async def ai_idle(page):
    await expect(page.locator('.editor-busy')).to_have_count(0, timeout=30000)


async def run(p, view, n):
    w, h = view
    phone = w < 900
    tag = 'phone' if phone else 'laptop'
    # pictures for this screen size
    cat = upload('cat.jpg', id=f'cat-{tag}')
    sign = upload('sign.png', id=f'sign-{tag}')
    spot = upload('spot.jpg', id=f'spot-{tag}')
    held = upload('sign.png', folder='ugc')
    for _ in range(120):  # background tags / text
        a = api('GET', f'/images/cat-{tag}').get('analysis', {})
        b = api('GET', f'/images/sign-{tag}').get('analysis', {})
        if 'tags' in a and 'text' in b:
            break
        await asyncio.sleep(0.25)

    browser = await p.chromium.launch(executable_path=CHROME, args=['--no-sandbox']) if CHROME else await p.chromium.launch()
    ctx = await browser.new_context(viewport={'width': w, 'height': h}, has_touch=phone, is_mobile=phone)
    page = await ctx.new_page()
    errors = []
    page.on('pageerror', lambda e: errors.append(str(e)))
    await page.goto(BASE + '/admin/')
    await page.fill('input[autocomplete="current-password"]', KEY)
    await page.get_by_role('button', name='Log in').click()
    await expect(page.get_by_role('heading', name='Home')).to_be_visible()

    # ---- the AI card: tags with scores, then "Analyse again" adds the safety score
    await page.goto(f'{BASE}/admin/images/cat-{tag}')
    card = page.locator('[data-testid=ai-card]')
    await expect(card).to_contain_text('cat')
    await expect(card.locator('.chip.on').filter(has_text='egyptian-cat')).to_be_visible()
    ok(f'{w}px: AI card lists the tags it found (added ones marked)')
    await page.get_by_role('button', name='Analyse again').click()
    await toast(page, 'Analysed')
    await expect(card).to_contain_text('approved')
    await expect(card.locator('.meter')).to_be_visible()
    ok(f'{w}px: Analyse again: safety score + decision')
    await card.scroll_into_view_if_needed()
    await shot(page, f'ai-card-{tag}.png')

    await page.goto(f'{BASE}/admin/images/sign-{tag}')
    await expect(page.locator('[data-testid=ai-card] pre.ocr')).to_contain_text('Grand Opening Sale')
    ok(f'{w}px: the text read from the picture, with Copy')
    await page.locator('[data-testid=ai-card]').scroll_into_view_if_needed()
    await shot(page, f'ai-text-{tag}.png')

    # ---- Library: search the text in pictures
    await page.goto(f'{BASE}/admin/library?ocr=opening')
    await expect(page.locator('.tile').filter(has_text=f'sign-{tag}')).to_be_visible()
    await expect(page.locator('.tile').filter(has_text=f'cat-{tag}')).to_have_count(0)
    await expect(page.locator('[data-testid=filter-ocr]')).to_have_value('opening')
    ok(f'{w}px: Library filter "Text in the picture"')
    await shot(page, f'ai-library-ocr-{tag}.png')

    # ---- Moderation: auto mode, the score of an unsure picture
    await page.goto(f'{BASE}/admin/moderation')
    await expect(page.locator('main, .main, body').first).to_contain_text('The AI scores new uploads')
    await expect(page.locator('.tile').filter(has_text=held['id']).locator('[data-testid=ai-score]')).to_contain_text('AI score')
    ok(f'{w}px: Moderation says auto, shows the AI score of waiting pictures')
    await shot(page, f'ai-moderation-{tag}.png')

    # ---- the editor: auto enhance + paint out the spot, saved as a new version
    await page.goto(f'{BASE}/admin/images/spot-{tag}')
    await page.get_by_role('button', name='Edit image').click()
    canvas = await drawn(page)
    modal = page.locator('.modal')
    await modal.get_by_role('button', name='Auto enhance').click()
    await ai_idle(page)
    await expect(modal.get_by_role('button', name='Auto enhance')).to_have_attribute('aria-pressed', 'true')
    await expect(modal.locator('.chip').filter(has_text='1. Auto enhance')).to_be_visible()
    ok(f'{w}px: editor: Auto enhance (server preview)')
    await modal.get_by_role('button', name='Remove object').click()
    await expect(page.locator('[data-testid=editor-brush]')).to_be_visible()
    box = await canvas.bounding_box()
    cx, cy = box['x'] + box['width'] / 2, box['y'] + box['height'] / 2
    # paint over the whole spot (r = 7% of the width): rings from the middle out
    import math
    for ring in (0.0, 0.025, 0.05, 0.075):
        rr = box['width'] * ring
        await page.mouse.move(cx + rr, cy)
        await page.mouse.down()
        for i in range(0, 25):
            t = i / 24 * 2 * math.pi
            await page.mouse.move(cx + rr * math.cos(t), cy + rr * math.sin(t))
        await page.mouse.up()
    await shot(page, f'ai-editor-brush-{tag}.png')
    await page.get_by_role('button', name='Remove painted area').click()
    await ai_idle(page)
    await expect(modal.locator('.chip').filter(has_text='2. Object removed')).to_be_visible()
    # the spot is gone in the preview
    # the new preview is decoded and drawn a moment after the step shows up: wait for it (up to 30 s)
    dark = 0
    for _ in range(120):
        dark = await canvas.evaluate("""(c) => { const g = c.getContext('2d'); const d = g.getImageData(c.width/2 - 4, c.height/2 - 4, 8, 8).data;
            let s = 0; for (let i = 0; i < d.length; i += 4) s += d[i] + d[i+1] + d[i+2]; return s / (d.length / 4) / 3; }""")
        if dark > 110:
            break
        await page.wait_for_timeout(250)
    assert dark > 110, dark
    ok(f'{w}px: editor: paint over the spot, Remove painted area: gone in the preview ({dark:.0f})')
    await shot(page, f'ai-editor-{tag}.png')
    await modal.get_by_role('button', name='Save as new version').click()
    await toast(page, 'Saved as version 2')
    after = api('GET', f'/images/spot-{tag}')
    assert after['version'] == 2 and after['format'] == 'jpeg' and after['width'] == 320, after
    ok(f'{w}px: editor: saved at full size as version 2 (still JPEG)')

    # ---- the editor: remove the background, saved as PNG
    await page.goto(f'{BASE}/admin/images/cat-{tag}')
    await page.get_by_role('button', name='Edit image').click()
    await drawn(page)
    await modal.get_by_role('button', name='Remove background').click()
    await ai_idle(page)
    await expect(modal).to_contain_text('Saved as PNG')
    await shot(page, f'ai-editor-background-{tag}.png')
    await modal.get_by_role('button', name='Save as new version').click()
    await toast(page, 'Saved as version 2')
    after = api('GET', f'/images/cat-{tag}')
    assert after['version'] == 2 and after['format'] == 'png' and after['width'] == 451, after
    ok(f'{w}px: editor: background removed, saved as PNG version 2')

    # ---- Settings lists the AI features
    await page.goto(f'{BASE}/admin/settings')
    await expect(page.locator('.kv').filter(has_text='AI tags')).to_contain_text('on upload')
    await expect(page.locator('.kv').filter(has_text='Background removal')).to_be_visible()
    ok(f'{w}px: Settings shows the AI features')

    await browser.close()
    return errors


async def main():
    async with async_playwright() as p:
        errors = await run(p, (390, 844), 0)
        errors += await run(p, (1366, 860), 1)
    if errors:
        print('JavaScript errors:', errors)
        sys.exit(1)
    print(f'dashboard AI e2e: {passed} checks passed')


asyncio.run(main())

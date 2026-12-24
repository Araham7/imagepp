#!/usr/bin/env python3
"""The dashboard (/admin) in a real browser, end to end.

  python3 tests/dashboard_e2e.py http://localhost:4000 "$API_KEY" [chrome-path]

Needs: pip install playwright (the browser: Chrome at /usr/bin/google-chrome, or `playwright install chromium`).
The server must have MASTER_SECRET set and MODERATION=manual MODERATION_FOLDERS=queue.
Every step runs on a phone-sized screen; a few run again on a laptop-sized one.
"""
import asyncio
import os
import sys
import tempfile

from playwright.async_api import async_playwright, expect

BASE = sys.argv[1].rstrip('/')
KEY = sys.argv[2]
CHROME = sys.argv[3] if len(sys.argv) > 3 else ('/usr/bin/google-chrome' if os.path.exists('/usr/bin/google-chrome') else None)
SHOTS = os.environ.get('SHOTS')  # folder for screenshots (optional)
FIX = os.path.join(os.path.dirname(os.path.abspath(__file__)), 'fixtures')
passed = 0


def ok(msg):
    global passed
    passed += 1
    print('ok -', msg, flush=True)


async def toast(page, text):
    await expect(page.locator('.toast').filter(has_text=text).first).to_be_visible(timeout=8000)


async def editor_ready(page):
    """the Edit image preview has drawn the picture (it starts as a 300x150 blank canvas)"""
    c = page.locator('[data-testid=editor-canvas]')
    await expect(c).to_be_visible(timeout=10000)
    for _ in range(100):
        if await c.evaluate('el => el.width !== 300 || el.height !== 150'):
            return
        await page.wait_for_timeout(100)
    raise AssertionError('the editor did not draw the image')


async def run(p, view):
    w, h = view
    browser = await p.chromium.launch(executable_path=CHROME, args=['--no-sandbox']) if CHROME else await p.chromium.launch()
    ctx = await browser.new_context(viewport={'width': w, 'height': h}, has_touch=w < 900, is_mobile=w < 900)
    page = await ctx.new_page()
    errors = []
    page.on('pageerror', lambda e: errors.append(str(e)))
    nav = (lambda name: page.locator('.tabbar, .sheet-menu').get_by_role('link', name=name)) if w < 900 else (lambda name: page.locator('.sidebar').get_by_role('link', name=name))

    async def go(name):
        if w < 900 and name not in ('Home', 'Library', 'Upload', 'Moderation'):
            await page.locator('.tabbar').get_by_role('button', name='More').click()
        await nav(name).first.click()
        await page.wait_for_load_state('networkidle')

    # ---- login
    await page.goto(BASE + '/admin/')
    await page.fill('input[autocomplete="current-password"]', 'wrong-key')
    await page.get_by_role('button', name='Log in').click()
    await expect(page.locator('.field-error')).to_contain_text('Wrong key')
    ok(f'{w}px: wrong key is refused')
    await page.fill('input[autocomplete="current-password"]', KEY)
    await page.get_by_role('button', name='Log in').click()
    await expect(page.get_by_role('heading', name='Home')).to_be_visible()
    ok(f'{w}px: login')
    if w >= 900:
        await expect(page.locator('.sidebar')).to_be_visible()
        await expect(page.locator('.tabbar')).to_be_hidden()
    else:
        await expect(page.locator('.tabbar')).to_be_visible()
        await expect(page.locator('.sidebar')).to_be_hidden()
    ok(f'{w}px: {"sidebar" if w >= 900 else "bottom tabs"}')

    if w >= 900:  # the rest once is enough on a laptop: logout
        await page.reload()
        await expect(page.get_by_role('heading', name='Home')).to_be_visible()
        ok(f'{w}px: still logged in after a reload (cookie)')
        await page.locator('.sidebar').get_by_role('button', name='Log out').click()
        await expect(page.get_by_role('button', name='Log in')).to_be_visible()
        ok(f'{w}px: logout')
        await browser.close()
        return errors

    # ---- upload two files (+ one into the moderated folder)
    await go('Upload')
    await page.locator('input[type=file]').first.set_input_files([os.path.join(FIX, 'photo.png'), os.path.join(FIX, 'photo.jpg')])
    await expect(page.locator('.upload-item svg[aria-label="Done"]')).to_have_count(2, timeout=15000)
    ok('upload: two files with progress, both done')
    await page.fill('input[list="up-folders"]', 'queue')
    await page.locator('input[type=file]').first.set_input_files([os.path.join(FIX, 'anim.gif')])
    await expect(page.locator('.upload-item svg[aria-label="Done"]')).to_have_count(3, timeout=15000)
    await expect(page.locator('.upload-item').first).to_contain_text('waiting for approval')
    ok('upload into a moderated folder: waiting for approval')

    # ---- library + detail
    await go('Library')
    await expect(page.locator('.tile')).to_have_count(3)
    ok('library: 3 images with thumbnails')
    for i in range(await page.locator('.tile img').count()):  # lazy: bring each into view
        await page.locator('.tile img').nth(i).scroll_into_view_if_needed()
    await page.wait_for_function("[...document.querySelectorAll('.tile img')].every(i => i.complete && i.naturalWidth > 0)", timeout=10000)
    await page.evaluate('window.scrollTo(0, 0)')
    ok('library: every thumbnail loaded (pending one through a signed URL)')
    await page.locator('.tile', has_text='png').first.click()
    await expect(page.locator('.preview img')).to_be_visible()
    ok('detail: preview')
    await page.get_by_role('button', name='Edit details').click()
    await page.locator('.modal .tag-input input').fill('hero, home ')
    await page.locator('.modal input[list="edit-folders"]').fill('site/home')
    await page.locator('.modal').get_by_role('button', name='Save').click()
    await toast(page, 'Saved')
    await expect(page.locator('.kv')).to_contain_text('hero')
    ok('detail: edit folder + tags')
    await page.get_by_role('button', name='Make private').click()
    await toast(page, 'Now private')
    await expect(page.locator('.kv')).to_contain_text('private')
    await expect(page.locator('.preview img')).to_be_visible()
    ok('detail: make private, preview still shows (signed)')
    await page.get_by_role('button', name='Make public').click()
    await toast(page, 'Now public')

    # ---- edit the image itself: a new version (0.17)
    img_id = page.url.rstrip('/').split('/')[-1]
    before = await page.evaluate(f"fetch('/api/v1/images/{img_id}').then(r => r.json())")
    await page.get_by_role('button', name='Edit image').click()
    await editor_ready(page)
    save = page.locator('.modal').get_by_role('button', name='Save as new version')
    await expect(save).to_be_disabled()
    ok('edit image: opens the picture, Save off until something changes')
    await page.locator('.modal').get_by_role('button', name='Right').click()
    await page.locator('.modal').get_by_role('radio', name='Square').click()
    await page.locator('.modal input[type=range]').last.evaluate("(el) => { const set = Object.getOwnPropertyDescriptor(HTMLInputElement.prototype, 'value').set; set.call(el, '40'); el.dispatchEvent(new Event('input', { bubbles: true })); }")
    if SHOTS:
        await page.screenshot(path=os.path.join(SHOTS, f'edit-image-{w}.png'))
    await save.click()
    await toast(page, f"Saved as version {before['version'] + 1}")
    after = await page.evaluate(f"fetch('/api/v1/images/{img_id}').then(r => r.json())")
    side = min(before['width'], before['height'])
    assert after['version'] == before['version'] + 1 and after['width'] == side and after['height'] == side, (before, after)
    assert after['folder'] == before['folder'] and after['tags'] == before['tags']
    ok(f"edit image: saved as version {after['version']}, square {side}x{side}, folder and tags kept")
    # a stale editor: another version saved meanwhile -> refused, nothing lost
    await page.get_by_role('button', name='Edit image').click()
    await editor_ready(page)
    status = await page.evaluate(f"""(async () => {{
        const png = await (await fetch('/img/{img_id}')).blob();
        const f = new FormData(); f.append('file', png, 'other.png');
        const csrf = (await (await fetch('/api/v1/session')).json()).csrfToken;
        return (await fetch('/api/v1/images/{img_id}', {{ method: 'PUT', body: f, headers: {{ 'X-CSRF-Token': csrf }} }})).status;
    }})()""")
    assert status == 200, status
    await page.locator('.modal').get_by_role('button', name='Left').click()
    # the page hears about the other save (live events) and says so; Save is off
    await expect(page.locator('.modal [role=alert]')).to_contain_text('while you were editing', timeout=10000)
    await expect(page.locator('.modal').get_by_role('button', name='Save as new version')).to_be_disabled()
    now = await page.evaluate(f"fetch('/api/v1/images/{img_id}').then(r => r.json())")
    assert now['version'] == after['version'] + 1, now
    ok('edit image: another version saved meanwhile -> warned, Save off, the newer one stays')
    await page.locator('.modal').get_by_role('button', name='Cancel').click()

    # ---- bulk: select two, add a tag
    await go('Library')
    await page.get_by_role('button', name='Select').click()
    await page.locator('.tile').nth(0).click()
    await page.locator('.tile').nth(1).click()
    await expect(page.locator('.selection-bar')).to_contain_text('2 selected')
    await page.get_by_role('button', name='Change…').click()
    await page.locator('.modal .tag-input input').fill('batch ')
    await page.locator('.modal').get_by_role('button', name='Apply to 2').click()
    await toast(page, '2 images updated')
    ok('bulk: 2 selected images tagged')
    await page.goto(BASE + '/admin/library?tag=batch')
    await expect(page.locator('.page-head')).to_contain_text('2 images match')
    ok('library: filter by tag from the URL')

    # ---- moderation
    await go('Moderation')
    await expect(page.locator('.tile')).to_have_count(1)
    await page.get_by_role('button', name='Approve').first.click()
    await toast(page, 'approved')
    await expect(page.get_by_text('Nothing waiting')).to_be_visible()
    ok('moderation: approve')

    # ---- folders & tags
    await go('Folders & tags')
    await page.get_by_role('button', name='Rename batch').click()
    await page.locator('.modal input').fill('group')
    await page.locator('.modal').get_by_role('button', name='Save').click()
    await toast(page, 'Renamed on 2')
    ok('tags: rename on every image')
    await page.get_by_role('button', name='Rename or move site/home').click()
    await page.locator('.modal input').fill('website/home')
    await page.locator('.modal').get_by_role('button', name='Save').click()
    await toast(page, 'moved to website/home/')
    ok('folders: move')

    # ---- playground
    await go('Playground')
    await expect(page.get_by_text('Valid')).to_be_visible()
    await expect(page.locator('.preview img')).to_be_visible()
    await page.locator('.tx-string').fill('w_abc')
    await expect(page.locator('.field-error')).to_be_visible()
    ok('playground: preview + invalid transformation explained')

    # ---- trash
    await go('Library')
    await page.locator('.tile').first.click()
    await page.get_by_role('button', name='Delete', exact=True).click()
    await page.locator('.modal').get_by_role('button', name='Delete').click()
    await toast(page, 'Moved to the trash')
    await go('Trash')
    await expect(page.locator('.tile')).to_have_count(1)
    await page.get_by_role('button', name='Restore').click()
    await toast(page, 'is back')
    ok('trash: delete + restore')

    # ---- keys, webhooks, presets, transforms, watermarks
    await go('API keys')
    await page.get_by_role('button', name='New key').click()
    await page.locator('.modal input').first.fill('e2e-site')
    await page.locator('.modal').get_by_role('button', name='Create key').click()
    await expect(page.locator('.secret-box').first).to_contain_text('ak_')
    ok('keys: new key, secret shown once')
    await page.locator('.modal').get_by_role('button', name='Done').click()

    await go('Webhooks')
    await page.get_by_role('button', name='New webhook').click()
    await page.locator('.modal input[type=url]').fill('https://example.com/e2e')
    await page.locator('.modal').get_by_role('button', name='Save').click()
    await expect(page.locator('.secret-box')).to_contain_text('whsec_')
    await page.locator('.modal').get_by_role('button', name='Done').click()
    await expect(page.get_by_text('https://example.com/e2e')).to_be_visible()
    ok('webhooks: new webhook, secret shown once')
    await page.get_by_role('button', name='Test').click()
    await page.get_by_role('button', name='Deliveries').click()
    await expect(page.locator('.modal .badge').first).to_be_visible(timeout=8000)
    ok('webhooks: test ping shows in deliveries')
    await page.locator('.modal').get_by_role('button', name='Close').click()

    await go('Presets & transforms')
    await page.get_by_role('button', name='New preset').click()
    await page.locator('.modal input').first.fill('e2e')
    await page.locator('.modal input[placeholder="avatars"]').fill('e2e-folder')
    await page.locator('.modal').get_by_role('button', name='Save').click()
    await toast(page, 'Preset e2e saved')
    await page.get_by_role('button', name='New', exact=True).click()
    await page.locator('.modal input').first.fill('thumb')
    await page.locator('.modal .tx-string').fill('w_100,h_100,c_fill')
    await page.locator('.modal').get_by_role('button', name='Save').click()
    await toast(page, 't_thumb saved')
    ok('presets + named transforms: create')

    await go('Watermarks')
    await page.get_by_role('button', name='New watermark').click()
    await page.locator('.modal input').first.fill('e2e')
    ids = await page.evaluate("fetch('/api/v1/images?limit=1').then(r => r.json()).then(d => d.images[0].id)")
    await page.locator('.modal input[list="wm-images"]').fill(ids)
    await expect(page.locator('.modal').get_by_role('button', name='Save')).to_be_disabled()
    await page.locator('.modal .tag-input input').first.fill('products ')
    await page.locator('.modal').get_by_role('button', name='Save').click()
    await toast(page, 'Watermark e2e saved')
    ok('watermarks: create')

    # ---- usage, audit, settings
    for name, text in [('Usage', 'Images delivered'), ('Audit log', 'session.login'), ('Settings', 'libvips')]:
        await go(name)
        await expect(page.get_by_text(text).first).to_be_visible()
        ok(f'{name.lower()}: loads')

    # ---- live events: an upload from elsewhere shows up on Home
    await go('Home')
    await page.wait_for_timeout(1500)
    await page.evaluate("""fetch('/api/v1/session').then(r => r.json()).then(s => {
        const f = new FormData(); f.append('file', new Blob([Uint8Array.from(atob('iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR42mNk+M9QDwADhgGAWjR9awAAAABJRU5ErkJggg=='), c => c.charCodeAt(0))], {type: 'image/png'}), 'dot.png');
        return fetch('/api/v1/upload', {method: 'POST', body: f, headers: {'X-CSRF-Token': s.csrfToken}});
    })""")
    await expect(page.locator('.feed-item').filter(has_text='Uploaded').first).to_be_visible(timeout=10000)
    ok('live events: new upload appears on Home by itself')

    await browser.close()
    return errors


async def moderator(p, base_key):
    """a moderate-only key sees only Moderation"""
    import json
    import urllib.request
    req = urllib.request.Request(BASE + '/api/v1/apps', data=json.dumps({'name': 'e2e-mod', 'permissions': ['moderate']}).encode(),
                                 headers={'Authorization': 'Bearer ' + base_key, 'Content-Type': 'application/json'})
    made = json.load(urllib.request.urlopen(req))
    browser = await p.chromium.launch(executable_path=CHROME, args=['--no-sandbox']) if CHROME else await p.chromium.launch()
    page = await (await browser.new_context(viewport={'width': 1280, 'height': 800})).new_page()
    await page.goto(BASE + '/admin/')
    await page.fill('input[autocomplete="current-password"]', made['id'] + ':' + made['secret'])
    await page.get_by_role('button', name='Log in').click()
    await expect(page.get_by_role('heading', name='Moderation')).to_be_visible()
    links = await page.locator('.sidebar nav a').all_inner_texts()
    assert [l.strip() for l in links] == ['Moderation', 'Settings'], links
    ok('moderate-only key: lands on Moderation, sees only Moderation + Settings')
    await browser.close()


async def main():
    async with async_playwright() as p:
        errors = await run(p, (390, 844))
        errors += await run(p, (1440, 900))
        await moderator(p, KEY)
    if errors:
        print('JavaScript errors:', errors)
        sys.exit(1)
    print(f'dashboard e2e: {passed} checks passed')


asyncio.run(main())

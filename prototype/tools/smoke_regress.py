# regression guard for UI rework: run after any chassis / layout change
#   cd dist && python3 -m http.server 8765 &   then   python3 tools/smoke_regress.py
import asyncio, json, sys
from playwright.async_api import async_playwright
FAIL = []
def check(ok, msg):
    print(('PASS ' if ok else 'FAIL ') + msg)
    if not ok: FAIL.append(msg)
async def main():
    async with async_playwright() as p:
        b = await p.chromium.launch(); pg = await b.new_page(viewport={"width": 1920, "height": 1080})
        errs = []; pg.on("pageerror", lambda e: errs.append(str(e)))
        await pg.goto("http://localhost:8765/index.html"); await pg.wait_for_timeout(500); await pg.click("#power"); await pg.wait_for_timeout(200)
        # 1. classes the mod-drag hover adds must not be styled by anything else (the proto-8 knob-vanishing bug)
        bad = await pg.evaluate("""(() => { const k = document.querySelector('.knob[data-path]'); const before = getComputedStyle(k).display + getComputedStyle(k).position;
            k.classList.add('modtgt'); const after = getComputedStyle(k).display + getComputedStyle(k).position; k.classList.remove('modtgt'); return before === after ? '' : before + ' -> ' + after; })()""")
        check(not bad, 'mod-drop highlight leaves knob layout alone ' + bad)
        # 2. drag every source onto knobs on every page: target never moves or hides while hovered, connection lands
        for page in ['osc', 'filt', 'fx']:
            await pg.click(f".pageseg button[data-v='{page}']"); await pg.wait_for_timeout(80)
            paths = await pg.evaluate("[...document.querySelectorAll('.knob[data-path]')].filter(k=>k.offsetParent).map(k=>k.dataset.path).slice(0,6)")
            for src_sel, src in [(".src[data-src='lfo1'] .grip", 'lfo1'), (".chip[data-src='vel']", 'vel'), (".mac[data-src='m1'] .grip", 'm1')]:
                for path in paths:
                    g = await (await pg.query_selector(src_sel)).bounding_box(); t = await pg.query_selector(f".knob[data-path='{path}']"); tb = await t.bounding_box()
                    await pg.mouse.move(g["x"] + 4, g["y"] + 4); await pg.mouse.down(); await pg.mouse.move(tb["x"] + tb["width"] / 2, tb["y"] + 15, steps=5); await pg.wait_for_timeout(40)
                    mid = await t.bounding_box(); vis = await t.evaluate("k => !!k.offsetParent && k.classList.contains('modtgt')")
                    await pg.mouse.up(); await pg.wait_for_timeout(30)
                    ok = vis and mid and abs(mid["x"] - tb["x"]) < 1 and abs(mid["y"] - tb["y"]) < 1
                    if not ok: check(False, f'{src} hover on {page}:{path} moved/hid the knob')
            n = await pg.evaluate("JSON.parse(zorpParams()).mods.length")
        check(not [f for f in FAIL if 'hover' in f], 'mod drag targets stay put on all pages')
        check(n >= 40, f'mod connections landed ({n})')
        # 2b. layout stays put: rack/page panel and row-1 panel heights identical across pages and osc modes
        HJS = "(() => [document.querySelector('.rack').getBoundingClientRect().height, document.getElementById('p-page').getBoundingClientRect().height, document.querySelector('#p-mod').getBoundingClientRect().top].map(Math.round).join(','))"
        hs = []
        for page in ['osc', 'filt', 'fx', 'osc']:
            await pg.click(f".pageseg button[data-v='{page}']"); await pg.wait_for_timeout(60); hs.append(await pg.evaluate(HJS))
        await pg.click("#p-osc1 .seg button:has-text('SMP')"); await pg.wait_for_timeout(60); hs.append(await pg.evaluate(HJS))
        await pg.click("#p-osc1 .seg button:has-text('SHP')"); await pg.wait_for_timeout(60)
        check(len(set(hs)) == 1, 'page panel / panel row do not jump across OSC·FILT·FX and SHP·SMP ' + str(set(hs)))
        # 2c. shape line popover opens from the osc screen and closes with Escape
        await pg.click(".pageseg button[data-v='osc']"); await pg.wait_for_timeout(60)
        cvb = await (await pg.query_selector('#p-osc1 canvas.scr')).bounding_box()
        await pg.mouse.click(cvb['x'] + cvb['width'] / 2, cvb['y'] + 30, button='right'); await pg.wait_for_timeout(120)
        nc = await pg.evaluate("document.querySelectorAll('.cardpop .cp-card').length")
        await pg.keyboard.press('Escape'); await pg.wait_for_timeout(60)
        check(nc >= 1 and not await pg.evaluate("!!document.querySelector('.cardpop')"), f'shape line opens ({nc} cards) and closes')
        # 3. FX/FILT order swap by drag
        fx = await (await pg.query_selector(".pageseg button[data-v='fx']")).bounding_box(); fl = await (await pg.query_selector(".pageseg button[data-v='filt']")).bounding_box()
        await pg.mouse.move(fx["x"] + 8, fx["y"] + 8); await pg.mouse.down(); await pg.mouse.move(fl["x"] + fl["width"] / 2 + 8, fx["y"] + 8, steps=8); await pg.mouse.up(); await pg.wait_for_timeout(100)
        check(await pg.evaluate("JSON.parse(zorpParams()).fxOrder") == 'filt', 'FX/FILT drag swaps the signal order')
        # 4. every preset loads and plays in mono and poly without errors
        names = await pg.evaluate("[...document.querySelectorAll('#preset option')].map(o=>o.value)")
        for nm in names:
            await pg.select_option('#preset', nm); await pg.keyboard.down('a'); await pg.wait_for_timeout(60); await pg.keyboard.up('a')
        check(len(names) > 5, f'{len(names)} presets cycled')
        st = await pg.evaluate("document.querySelector('#power').title"); check('RUN' in st, 'engine running: ' + st[:60])
        check(not errs, 'no page errors ' + '; '.join(errs[:3]))
        await b.close()
    sys.exit(1 if FAIL else 0)
asyncio.run(main())

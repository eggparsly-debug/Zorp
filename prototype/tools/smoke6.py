import asyncio
from playwright.async_api import async_playwright
async def main():
    async with async_playwright() as p:
        b = await p.chromium.launch(args=["--autoplay-policy=no-user-gesture-required"])
        pg = await b.new_page(viewport={"width": 1920, "height": 1080})
        logs = []; pg.on("console", lambda m: logs.append(f"{m.type}: {m.text}")); pg.on("pageerror", lambda e: logs.append(f"PAGEERROR: {e}"))
        await pg.goto("http://localhost:8765/index.html"); await pg.wait_for_timeout(500)
        await pg.click("#power"); await pg.wait_for_timeout(400)
        await pg.select_option("#preset", "Mod tour"); await pg.wait_for_timeout(300)
        k = await pg.query_selector('.knob[data-path="osc1.ph.offset"]'); kb = await k.bounding_box()
        await pg.mouse.click(kb["x"]+20, kb["y"]+20, button="right"); await pg.wait_for_timeout(300)
        # turn on REVERSE in the mod panel and drag its pie
        await pg.click(".modbox .mbt >> text=REVERSE"); await pg.wait_for_timeout(200)
        print("menus open:", await pg.evaluate("document.querySelectorAll('.cmenu').length"))
        pie = await pg.query_selector(".bigpie"); pb = await pie.bounding_box()
        await pg.keyboard.down("a"); await pg.wait_for_timeout(500)
        await pg.screenshot(path="out/ui7_knobmenus.png")
        await pg.keyboard.press("Escape"); await pg.keyboard.up("a")
        # source menu on LFO 1 -> Use as playhead submenu
        src = await pg.query_selector('.src[data-src="lfo1"]'); sb = await src.bounding_box()
        await pg.mouse.click(sb["x"]+60, sb["y"]+10, button="right"); await pg.wait_for_timeout(200)
        it = await pg.query_selector(".cmenu .mi >> text=Use as playhead for…"); ib = await it.bounding_box(); await pg.mouse.move(ib["x"]+20, ib["y"]+8); await pg.wait_for_timeout(250)
        await pg.screenshot(path="out/ui7_srcmenu.png")
        await pg.keyboard.press("Escape")
        # PB chip menu -> edit scale
        chip = await pg.query_selector('.chip[data-src="pb"]'); cb = await chip.bounding_box()
        await pg.mouse.click(cb["x"]+10, cb["y"]+8, button="right"); await pg.wait_for_timeout(200)
        await pg.click(".cmenu .mi >> text=Edit scale…"); await pg.wait_for_timeout(300)
        await pg.select_option(".scalebox select.msel >> nth=1", "Dorian"); await pg.wait_for_timeout(200)
        await pg.screenshot(path="out/ui7_scale.png")
        await pg.keyboard.press("Escape")
        # osc screen menu + keyboard focus on a knob
        cv = await pg.query_selector("#p-osc1 canvas"); vb = await cv.bounding_box()
        await pg.mouse.click(vb["x"]+100, vb["y"]+40, button="right"); await pg.wait_for_timeout(200)
        print("screen menu items:", await pg.evaluate("[...document.querySelectorAll('.cmenu .ml')].map(x=>x.textContent).join(' | ')"))
        await pg.keyboard.press("Escape")
        lv = await pg.query_selector('.knob[data-path="osc1.level"]'); await lv.focus()
        before = await pg.evaluate("JSON.parse(window.zorpParams()).osc1.level")
        for _ in range(5): await pg.keyboard.press("ArrowDown")
        after = await pg.evaluate("JSON.parse(window.zorpParams()).osc1.level"); print("keyboard knob:", before, "->", round(after, 3))
        # jitter check: knob bounding boxes stay identical during a mod drag
        g = await pg.query_selector('.src[data-src="lfo2"] .grip'); gb = await g.bounding_box()
        boxes0 = await pg.evaluate("[...document.querySelectorAll('#p-osc1 .knob')].map(k=>{const r=k.getBoundingClientRect();return [r.x,r.y].map(v=>v.toFixed(2)).join(',')}).join(';')")
        await pg.mouse.move(gb["x"]+4, gb["y"]+4); await pg.mouse.down()
        moved = []
        for i in range(12):
            await pg.mouse.move(gb["x"]+40+i*40, gb["y"]-200-i*15, steps=3); await pg.wait_for_timeout(30)
            moved.append(await pg.evaluate("[...document.querySelectorAll('#p-osc1 .knob')].map(k=>{const r=k.getBoundingClientRect();return [r.x,r.y].map(v=>v.toFixed(2)).join(',')}).join(';')"))
        await pg.mouse.up()
        print("knobs moved during drag:", any(m != boxes0 for m in moved))
        print("\n".join(l for l in logs if 'rror' in l))
        await b.close()
asyncio.run(main())

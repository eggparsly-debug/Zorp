import asyncio
from playwright.async_api import async_playwright
async def main():
    async with async_playwright() as p:
        b = await p.chromium.launch(args=["--autoplay-policy=no-user-gesture-required"])
        pg = await b.new_page(viewport={"width": 1920, "height": 1080})
        logs = []; pg.on("console", lambda m: logs.append(f"{m.type}: {m.text}")); pg.on("pageerror", lambda e: logs.append(f"PAGEERROR: {e}"))
        await pg.goto("http://localhost:8765/index.html"); await pg.wait_for_timeout(500)
        await pg.click("#power"); await pg.wait_for_timeout(600)
        await pg.select_option("#preset", "Mod tour"); await pg.wait_for_timeout(400)
        # drag LFO 1 grip onto OSC 2 'fine' knob
        grip = await pg.query_selector(".src:nth-child(4) .grip"); gb = await grip.bounding_box()
        target = await pg.query_selector('#p-osc2 .knob[data-path="osc2.warpAmt"] .cap'); tb = await target.bounding_box()
        await pg.mouse.move(gb["x"]+5, gb["y"]+5); await pg.mouse.down(); await pg.mouse.move(tb["x"]+10, tb["y"]+10, steps=12); await pg.mouse.up()
        await pg.wait_for_timeout(200)
        n = await pg.evaluate("document.querySelectorAll('#p-osc2 .knob[data-path=\"osc2.warpAmt\"] .pie').length"); print("pies on osc2.warpAmt:", n)
        pie = await pg.query_selector('#p-osc2 .knob[data-path="osc2.warpAmt"] .pie'); pb = await pie.bounding_box()
        await pg.mouse.move(pb["x"]+5, pb["y"]+5)
        for _ in range(6): await pg.mouse.wheel(0, -100)
        await pg.select_option('#p-osc2 select.msel', 'drive')
        # select LFO1 tab to see editor, play notes
        await pg.click(".src:nth-child(4)"); await pg.wait_for_timeout(100)
        await pg.keyboard.down("a"); await pg.keyboard.down("t"); await pg.wait_for_timeout(1200)
        dev = await pg.query_selector("#dev"); db = await dev.bounding_box(); print("device:", round(db["width"]), round(db["height"]))
        await pg.screenshot(path="out/ui4.png", clip={"x": db["x"]-6, "y": db["y"]-6, "width": db["width"]+12, "height": db["height"]+12})
        await pg.click(".src:nth-child(2)"); await pg.wait_for_timeout(400)
        await pg.screenshot(path="out/ui4_env2.png", clip={"x": db["x"]-6, "y": db["y"]+db["height"]*0.55, "width": db["width"]+12, "height": db["height"]*0.47})
        await pg.keyboard.up("a"); await pg.keyboard.up("t")
        print("stat:", await pg.evaluate("document.querySelector('#stat').textContent"))
        print("\n".join(l for l in logs if 'rror' in l))
        await b.close()
asyncio.run(main())

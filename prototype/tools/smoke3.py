import asyncio, sys
from playwright.async_api import async_playwright
async def main():
    async with async_playwright() as p:
        b = await p.chromium.launch(args=["--autoplay-policy=no-user-gesture-required"])
        pg = await b.new_page(viewport={"width": 1920, "height": 1080})
        logs = []; pg.on("console", lambda m: logs.append(f"{m.type}: {m.text}")); pg.on("pageerror", lambda e: logs.append(f"PAGEERROR: {e}"))
        await pg.goto("http://localhost:8765/index.html"); await pg.wait_for_timeout(500)
        await pg.click("#power"); await pg.wait_for_timeout(800)
        await pg.select_option("#preset", "Folded bass"); await pg.wait_for_timeout(500)
        # osc2 -> LFO view
        await pg.click("#p-osc2 .seg >> text=LFO"); await pg.wait_for_timeout(200)
        cv = await pg.query_selector("#p-osc2 canvas"); bb = await cv.bounding_box()
        # add a point by double-click, then drag it
        await pg.mouse.dblclick(bb["x"] + bb["width"]*0.3, bb["y"] + bb["height"]*0.3); await pg.wait_for_timeout(100)
        await pg.mouse.move(bb["x"] + bb["width"]*0.3, bb["y"] + bb["height"]*0.3); await pg.mouse.down(); await pg.mouse.move(bb["x"] + bb["width"]*0.4, bb["y"] + bb["height"]*0.2, steps=5); await pg.mouse.up()
        # bend a segment
        await pg.mouse.move(bb["x"] + bb["width"]*0.7, bb["y"] + bb["height"]*0.5); await pg.mouse.down(); await pg.mouse.move(bb["x"] + bb["width"]*0.7, bb["y"] + bb["height"]*0.2, steps=5); await pg.mouse.up()
        # envelope: drag the decay/sustain node
        ev = await pg.query_selector("#p-env canvas"); eb = await ev.bounding_box()
        pure_lfo = await pg.query_selector("#p-pure .seg >> text=LFO"); await pure_lfo.click()
        await pg.keyboard.down("a"); await pg.keyboard.down("g"); await pg.wait_for_timeout(900)
        dev = await pg.query_selector("#dev"); db = await dev.bounding_box(); print("device:", round(db["width"]), round(db["height"]))
        await pg.screenshot(path="out/ui3.png", clip={"x": db["x"]-6, "y": db["y"]-6, "width": db["width"]+12, "height": db["height"]+12})
        await pg.keyboard.up("a"); await pg.keyboard.up("g"); await pg.wait_for_timeout(300)
        await pg.screenshot(path="out/ui3_release.png", clip={"x": db["x"]-6, "y": db["y"]-6, "width": db["width"]+12, "height": db["height"]+12})
        pts = await pg.evaluate("document.querySelector('#stat').textContent"); print("stat:", pts)
        print("\n".join(l for l in logs if 'rror' in l))
        await b.close()
asyncio.run(main())

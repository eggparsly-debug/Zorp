import asyncio, sys
from playwright.async_api import async_playwright
URL = sys.argv[1]; FORCE_FALLBACK = len(sys.argv) > 2
async def main():
    async with async_playwright() as p:
        b = await p.chromium.launch(args=["--autoplay-policy=no-user-gesture-required"])
        pg = await b.new_page(viewport={"width": 1920, "height": 1080})
        logs = []; pg.on("console", lambda m: logs.append(f"{m.type}: {m.text}")); pg.on("pageerror", lambda e: logs.append(f"PAGEERROR: {e}"))
        if FORCE_FALLBACK:
            await pg.add_init_script("AudioWorklet.prototype.addModule = function(){ return Promise.reject(new Error('blocked for test')); };")
        await pg.goto(URL); await pg.wait_for_timeout(500)
        await pg.click("#power"); await pg.wait_for_timeout(800)
        await pg.select_option("#preset", "Singing saw"); await pg.wait_for_timeout(2500)
        await pg.keyboard.down("d"); await pg.keyboard.down("g"); await pg.wait_for_timeout(1500)
        print("stat:", await pg.evaluate("document.querySelector('#stat').textContent"))
        dev = await pg.query_selector("#dev"); bb = await dev.bounding_box(); print("device px:", bb["width"], bb["height"])
        await pg.screenshot(path="out/ui2_singing.png", clip={"x": bb["x"]-10, "y": bb["y"]-10, "width": bb["width"]+20, "height": bb["height"]+20})
        await pg.keyboard.up("d"); await pg.keyboard.up("g")
        await pg.select_option("#preset", "Glide vocal"); await pg.wait_for_timeout(2500)
        await pg.keyboard.down("a"); await pg.wait_for_timeout(1500)
        print("stat:", await pg.evaluate("document.querySelector('#stat').textContent"))
        await pg.screenshot(path="out/ui2_glide.png", clip={"x": bb["x"]-10, "y": bb["y"]-10, "width": bb["width"]+20, "height": bb["height"]+20})
        await pg.keyboard.up("a")
        print("\n".join(l for l in logs if 'error' in l.lower() or 'warn' in l.lower())[:2000])
        await b.close()
asyncio.run(main())

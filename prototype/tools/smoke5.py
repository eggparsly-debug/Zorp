import asyncio
from playwright.async_api import async_playwright
async def main():
    async with async_playwright() as p:
        b = await p.chromium.launch(args=["--autoplay-policy=no-user-gesture-required"])
        pg = await b.new_page(viewport={"width": 1920, "height": 1080})
        logs = []; pg.on("console", lambda m: logs.append(f"{m.type}: {m.text}")); pg.on("pageerror", lambda e: logs.append(f"PAGEERROR: {e}"))
        await pg.goto("http://localhost:8765/index.html"); await pg.wait_for_timeout(500)
        await pg.click("#power"); await pg.wait_for_timeout(500)
        dev = await pg.query_selector("#dev")
        await pg.select_option("#preset", "Folded bass"); await pg.wait_for_timeout(300)
        await pg.keyboard.down("a"); await pg.wait_for_timeout(700)
        db = await dev.bounding_box(); clip = {"x": db["x"]-6, "y": db["y"]-6, "width": db["width"]+12, "height": db["height"]*0.62}
        await pg.screenshot(path="out/ui5_warp.png", clip=clip); await pg.keyboard.up("a")
        await pg.select_option("#preset", "Acid"); await pg.wait_for_timeout(200)
        await pg.click("#p-page .seg >> text=FILT"); await pg.wait_for_timeout(200)
        await pg.keyboard.down("s"); await pg.wait_for_timeout(150); await pg.keyboard.up("s"); await pg.keyboard.down("d"); await pg.wait_for_timeout(300)
        await pg.screenshot(path="out/ui5_filt.png", clip=clip); await pg.keyboard.up("d")
        await pg.select_option("#preset", "Vowel pad"); await pg.wait_for_timeout(200)
        # set filter 2 and 3 on to show harmonic and analog response
        await pg.click("#p-f2 .pwr"); await pg.click("#p-f3 .pwr")
        await pg.keyboard.down("a"); await pg.keyboard.down("g"); await pg.wait_for_timeout(900)
        db = await dev.bounding_box(); clip = {"x": db["x"]-6, "y": db["y"]-6, "width": db["width"]+12, "height": db["height"]*0.62}
        await pg.screenshot(path="out/ui5_vowel.png", clip=clip)
        await pg.click("#p-page .seg >> text=B · 4–6"); await pg.wait_for_timeout(200)
        await pg.screenshot(path="out/ui5_bankB.png", clip=clip)
        await pg.keyboard.up("a"); await pg.keyboard.up("g")
        print("device:", round(db["width"]), round(db["height"]))
        print("stat:", await pg.evaluate("document.querySelector('#stat').textContent"))
        print("\n".join(l for l in logs if 'rror' in l))
        await b.close()
asyncio.run(main())

import asyncio, sys
from playwright.async_api import async_playwright
async def main():
    async with async_playwright() as p:
        b = await p.chromium.launch(args=["--autoplay-policy=no-user-gesture-required"])
        pg = await b.new_page(viewport={"width": 1400, "height": 1000})
        logs = []
        pg.on("console", lambda m: logs.append(f"{m.type}: {m.text}"))
        pg.on("pageerror", lambda e: logs.append(f"PAGEERROR: {e}"))
        await pg.goto("http://localhost:8765/index.html")
        await pg.wait_for_timeout(500)
        await pg.screenshot(path="out/ui_before.png")
        await pg.click("#power"); await pg.wait_for_timeout(800)
        # load the Singing saw preset (sample osc) and Glide vocal (pure)
        await pg.click("text=Glide vocal"); await pg.wait_for_timeout(2500)
        await pg.keyboard.down("a"); await pg.wait_for_timeout(1500)
        await pg.screenshot(path="out/ui_glide.png")
        await pg.keyboard.up("a")
        await pg.click("text=Singing saw"); await pg.wait_for_timeout(2500)
        await pg.keyboard.down("d"); await pg.wait_for_timeout(1200)
        await pg.screenshot(path="out/ui_singing.png")
        await pg.keyboard.up("d"); await pg.wait_for_timeout(300)
        await pg.click("text=Init"); await pg.wait_for_timeout(300)
        await pg.screenshot(path="out/ui_init.png")
        st = await pg.evaluate("document.querySelector('#toast').textContent")
        print("toast:", st)
        print("\n".join(logs[-30:]))
        await b.close()
asyncio.run(main())

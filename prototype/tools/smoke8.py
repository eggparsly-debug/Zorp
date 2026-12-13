import asyncio
from playwright.async_api import async_playwright
async def main():
    async with async_playwright() as p:
        b = await p.chromium.launch(args=["--autoplay-policy=no-user-gesture-required"])
        pg = await b.new_page(viewport={"width": 1920, "height": 1080})
        logs = []; pg.on("pageerror", lambda e: logs.append(f"PAGEERROR: {e}"))
        await pg.goto("http://localhost:8765/index.html"); await pg.wait_for_timeout(500)
        await pg.click("#power"); await pg.wait_for_timeout(400)
        await pg.select_option("#preset", "Metal chug"); await pg.wait_for_timeout(200)
        await pg.click(".pageseg >> text=FX"); await pg.wait_for_timeout(200)
        dev = await pg.query_selector("#dev"); db = await dev.bounding_box(); clip = {"x": db["x"]-4, "y": db["y"]-4, "width": db["width"]+8, "height": db["height"]*0.58}
        await pg.keyboard.down("a"); await pg.keyboard.down("g"); await pg.wait_for_timeout(700)
        await pg.screenshot(path="out/ui9_drive.png", clip=clip)
        await pg.click("#p-page .bankrow .seg >> text=TONE"); await pg.wait_for_timeout(200); await pg.screenshot(path="out/ui9_tone.png", clip=clip)
        await pg.click("#p-page .bankrow .seg >> text=SPACE"); await pg.wait_for_timeout(200)
        for k in ['#p-x7', '#p-x8', '#p-x9']: await pg.click(k + ' .pwr')
        await pg.wait_for_timeout(300); await pg.screenshot(path="out/ui9_space.png", clip=clip)
        await pg.keyboard.up("a"); await pg.keyboard.up("g")
        # drag FX past FILT
        fxb = await pg.query_selector(".pageseg button[data-v='fx']"); fb = await fxb.bounding_box()
        fl = await pg.query_selector(".pageseg button[data-v='filt']"); lb = await fl.bounding_box()
        await pg.mouse.move(fb["x"]+10, fb["y"]+8); await pg.mouse.down(); await pg.mouse.move(lb["x"]+lb["width"]/2+10, fb["y"]+8, steps=8); await pg.mouse.up(); await pg.wait_for_timeout(200)
        print("order after drag:", await pg.evaluate("JSON.parse(window.zorpParams()).fxOrder"), await pg.evaluate("[...document.querySelectorAll('.pageseg button')].map(b=>b.textContent).join(' ')"))
        await pg.select_option("#preset", "Cycle glitch"); await pg.wait_for_timeout(2500)
        await pg.click(".pageseg >> text=FX"); await pg.click("#p-page .bankrow .seg >> text=DRIVE"); await pg.keyboard.down("d"); await pg.wait_for_timeout(800)
        print("stat:", await pg.evaluate("document.querySelector('#stat').textContent"))
        await pg.keyboard.up("d")
        print("\n".join(logs))
        await b.close()
asyncio.run(main())

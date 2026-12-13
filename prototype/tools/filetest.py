import asyncio
from playwright.async_api import async_playwright
async def main():
    async with async_playwright() as p:
        b = await p.chromium.launch(args=["--autoplay-policy=no-user-gesture-required"])
        pg = await b.new_page()
        logs=[]; pg.on("console", lambda m: logs.append(m.text)); pg.on("pageerror", lambda e: logs.append("ERR "+str(e)))
        await pg.goto("file:///home/claude/zorp/dist/index.html"); await pg.wait_for_timeout(400)
        await pg.click("#power"); await pg.wait_for_timeout(1500)
        print("toast:", await pg.evaluate("document.querySelector('#toast').textContent"))
        print("power:", await pg.evaluate("document.querySelector('#power').textContent"))
        print(logs)
        await b.close()
asyncio.run(main())

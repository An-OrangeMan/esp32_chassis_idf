"""Exercise the embedded page in a mobile-sized browser against a mocked API."""
import asyncio
import json
import pathlib
import sys
import threading
from http.server import SimpleHTTPRequestHandler, ThreadingHTTPServer

ROOT = pathlib.Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT/'tools/.web-test-deps'))
from playwright.async_api import async_playwright


async def main():
    class Handler(SimpleHTTPRequestHandler):
        def __init__(self, *args, **kwargs):
            super().__init__(*args, directory=str(ROOT/'main'), **kwargs)
        def log_message(self, *args):
            pass
    server = ThreadingHTTPServer(('127.0.0.1', 0), Handler)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    state = dict(owner=False, locked=False, offline=False, delay_claim=False, fault=0)
    commands, errors = [], []
    async def api(route):
        if state['offline']:
            await route.abort()
            return
        path = route.request.url.rsplit('/', 1)[-1]
        code, data = 200, {'ok': True}
        if path == 'status':
            wheel = dict(valid=True, voltage=123, temperature=31, position=1200, speed=0)
            data = dict(fault=state['fault'], owner=state['owner'], locked=state['locked'], tcp=False,
                        bench=True, left=wheel, right=wheel)
        elif path == 'session':
            state.update(owner=True, locked=False)
            data = dict(token='0000000000000001', lease_ms=600)
            if state['delay_claim']:
                await asyncio.sleep(0.3)
        elif path == 'stop':
            state.update(owner=False, locked=True)
        elif path == 'command':
            command = route.request.post_data.split(' ', 2)[2]
            commands.append(command)
            if command == 'R':
                state['owner'] = False
            elif not state['owner']:
                code, data = 403, {'error': 'session'}
        await route.fulfill(status=code, content_type='application/json', body=json.dumps(data))
    async with async_playwright() as p:
        browser = await p.chromium.launch(executable_path='C:/Program Files (x86)/Microsoft/Edge/Application/msedge.exe', headless=True)
        context = await browser.new_context(viewport={'width': 390, 'height': 844}, is_mobile=True, has_touch=True, device_scale_factor=1)
        await context.route('**/api/**', api)
        page = await context.new_page()
        page.on('pageerror', lambda error: errors.append(str(error)))
        await page.goto(f'http://127.0.0.1:{server.server_port}/index.html')
        await page.wait_for_function("!document.getElementById('enable').disabled")
        assert await page.evaluate('document.documentElement.scrollWidth <= innerWidth')
        await page.locator('#enable').click()
        await page.wait_for_function("document.getElementById('pad').getAttribute('aria-disabled')==='false'")
        await page.screenshot(path=str(ROOT/'build/web-mobile.png'), full_page=True)
        box = await page.locator('#pad').bounding_box()
        x, y = box['x']+box['width']/2, box['y']+box['height']/2
        await page.mouse.move(x, y-55)
        await page.mouse.down()
        await page.wait_for_timeout(250)
        await page.mouse.up()
        await page.wait_for_timeout(100)
        assert any(c.startswith('J ') and int(c.split()[1]) > 0 for c in commands)
        assert 'S' in commands
        print('PASS: mobile layout, forward joystick, release sends stop')
        idle_start=len(commands)
        await page.wait_for_timeout(300)
        assert commands[idle_start:] and all(c=='S' for c in commands[idle_start:])
        print('PASS: idle renewals repeat stop, so reordering cannot preserve motion')
        await page.mouse.move(x+50, y)
        await page.mouse.down()
        await page.wait_for_timeout(150)
        stops = commands.count('S')
        await page.evaluate("document.getElementById('pad').dispatchEvent(new PointerEvent('pointercancel',{pointerId:pointer}))")
        await page.mouse.up()
        await page.wait_for_timeout(100)
        assert commands.count('S') > stops
        print('PASS: pointer cancellation sends stop')
        await page.evaluate("Object.defineProperty(document,'hidden',{configurable:true,value:true});document.dispatchEvent(new Event('visibilitychange'))")
        await page.wait_for_timeout(100)
        assert 'R' in commands
        assert await page.locator('#pad').get_attribute('aria-disabled') == 'true'
        await page.evaluate("Object.defineProperty(document,'hidden',{configurable:true,value:false});document.dispatchEvent(new Event('visibilitychange'))")
        await page.wait_for_timeout(600)
        assert await page.locator('#pad').get_attribute('aria-disabled') == 'true'
        print('PASS: background releases control; foreground does not auto-arm')
        await page.locator('#enable').click()
        await page.wait_for_function("document.getElementById('pad').getAttribute('aria-disabled')==='false'")
        state['offline'] = True
        await page.wait_for_timeout(800)
        assert await page.locator('#pad').get_attribute('aria-disabled') == 'true'
        print('PASS: network failure disarms control')
        state.update(offline=False, owner=False, locked=False)
        await page.wait_for_timeout(650)
        state['delay_claim'] = True
        await page.locator('#enable').click()
        await page.wait_for_timeout(50)
        await page.locator('#stop').click()
        await page.wait_for_timeout(500)
        assert await page.locator('#pad').get_attribute('aria-disabled') == 'true'
        assert not state['owner']
        print('PASS: emergency stop cancels an in-flight claim')
        state.update(delay_claim=False, owner=True)
        await page.wait_for_timeout(600)
        assert await page.locator('#enable').is_disabled()
        print('PASS: another controller disables claim button')
        state['owner'] = False
        await page.wait_for_timeout(600)
        await page.locator('#enable').click()
        await page.wait_for_function("document.getElementById('pad').getAttribute('aria-disabled')==='false'")
        state.update(fault=3, owner=False)
        await page.wait_for_timeout(650)
        assert await page.locator('#enable').is_disabled()
        assert await page.locator('#pad').get_attribute('aria-disabled') == 'true'
        assert '等待舵机通信稳定' in await page.locator('#sessionHint').inner_text()
        state['fault'] = 0
        await page.wait_for_timeout(650)
        assert not await page.locator('#enable').is_disabled()
        assert await page.locator('#pad').get_attribute('aria-disabled') == 'true'
        assert '通信已恢复' in await page.locator('#sessionTitle').inner_text()
        print('PASS: chassis fault disarms; stable recovery permits explicit re-enable only')
        await page.set_viewport_size({'width':1280,'height':900})
        await page.wait_for_timeout(600)
        await page.screenshot(path=str(ROOT/'build/web-desktop.png'), full_page=True)
        assert await page.evaluate('document.documentElement.scrollWidth <= innerWidth')
        assert not errors, errors
        await browser.close()
    server.shutdown()
    print('PASS: desktop layout and no JavaScript errors')

if __name__ == '__main__':
    asyncio.run(main())

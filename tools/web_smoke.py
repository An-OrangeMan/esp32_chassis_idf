"""Check the real ESP32 HTTP API and optional browser-controlled motion.

Connect to chassis Wi-Fi first. Default tests do not move the chassis.
--motion runs a short joystick pulse through the actual embedded page.
"""
import argparse
import asyncio
import json
import http.client
import pathlib
import socket
import sys
import time

ROOT = pathlib.Path(__file__).resolve().parents[1]
CONNECTION = http.client.HTTPConnection('192.168.4.1', timeout=3)


def request(path, body=None, expected=200):
    data = None if body is None else body.encode('ascii')
    CONNECTION.request('GET' if body is None else 'POST', path, body=data,
                       headers={'Content-Type': 'text/plain'})
    response = CONNECTION.getresponse()
    raw = response.read().decode()
    assert response.status == expected, (path, response.status, raw)
    return json.loads(raw) if raw.startswith('{') else raw


def api_checks():
    assert 'CHASSIS' in request('/')
    request('/api/stop', '')
    state = request('/api/status')
    assert state['fault'] == 0 and state['left']['valid'] and state['right']['valid'], state
    token = request('/api/session', '')['token']
    request('/api/session', '', 409)
    request('/api/command', 'ffffffffffffffff 1 J 0 0', 403)
    request('/api/command', token+' 1 J 0 0')
    request('/api/command', token+' 3 S')
    request('/api/command', token+' 2 J 5 0', 409)  # Delayed motion must never execute.
    bad = [token+' 100 J 101 0', token+' 100 J 1', token+' 9999999999999999999 J 0 0',
           token+' 100 S\x00J 5 0', 'x'*120]
    for seq, body in enumerate(bad, 4):
        request('/api/command', token+f' {seq} H')
        request('/api/command', body, 400)
    request('/api/command', token+' 9 H')
    with socket.create_connection(('192.168.4.1',8888), timeout=2) as tcp:
        assert tcp.recv(64) == b'', 'TCP must not take over an active browser'
    time.sleep(.7)
    assert not request('/api/status')['owner']
    request('/api/command', token+' 10 J 5 0', 403)
    token = request('/api/session', '')['token']
    request('/api/stop', '')
    request('/api/command', token+' 1 J 5 0', 403)
    assert request('/api/status')['locked']
    token = request('/api/session', '')['token']
    request('/api/command', token+' 1 R')
    time.sleep(.1)
    with socket.create_connection(('192.168.4.1',8888), timeout=2) as tcp:
        tcp.sendall(b'?\n')
        assert tcp.recv(256).startswith(b'P ')
        request('/api/session', '', 409)
        tcp.sendall(b'S\n')
        assert tcp.recv(256) == b'ok\r\n'
    time.sleep(.1)
    print('PASS: HTTP API, ownership, stale packets, malformed requests, expiry, emergency stop, TCP compatibility', flush=True)


async def browser_motion():
    sys.path.insert(0, str(ROOT/'tools/.web-test-deps'))
    from playwright.async_api import async_playwright
    async with async_playwright() as p:
        browser = await p.chromium.launch(executable_path='C:/Program Files (x86)/Microsoft/Edge/Application/msedge.exe', headless=True)
        context = await browser.new_context(viewport={'width':390,'height':844}, is_mobile=True, has_touch=True)
        page = await context.new_page()
        errors=[]
        page.on('pageerror',lambda error:errors.append(str(error)))
        try:
            await page.goto('http://192.168.4.1/')
            await page.wait_for_function("!document.getElementById('enable').disabled",timeout=5000)
            await page.locator('#speed').fill('5')
            await page.locator('#enable').click()
            await page.wait_for_function("document.getElementById('pad').getAttribute('aria-disabled')==='false'")
            await page.screenshot(path=str(ROOT/'build/web-board-mobile.png'),full_page=True)
            before = request('/api/status')
            box = await page.locator('#pad').bounding_box()
            await page.mouse.move(box['x']+box['width']/2,box['y']+box['height']*.19)
            await page.mouse.down()
            await page.wait_for_timeout(400)
            await page.mouse.up()
            await page.wait_for_timeout(200)
            after = request('/api/status')
            deltas=[(after[k]['position']-before[k]['position']+2048)%4096-2048 for k in ('left','right')]
            print('Browser joystick encoder displacement:',deltas,flush=True)
            assert deltas[0]>15 and deltas[1]<-15, (before,after)
            await page.wait_for_timeout(500)
            baseline=request('/api/status')
            for _ in range(5):
                await page.wait_for_timeout(100)
                current=request('/api/status')
                assert all(abs((current[k]['position']-baseline[k]['position']+2048)%4096-2048)<=8 for k in ('left','right')), current
            await page.evaluate("Object.defineProperty(document,'hidden',{configurable:true,value:true});document.dispatchEvent(new Event('visibilitychange'))")
            await page.wait_for_timeout(150)
            assert not request('/api/status')['owner']
            await page.evaluate("Object.defineProperty(document,'hidden',{configurable:true,value:false});document.dispatchEvent(new Event('visibilitychange'))")
            await page.wait_for_timeout(600)
            assert await page.locator('#pad').get_attribute('aria-disabled')=='true'
            await page.locator('#stop').click()
            await page.wait_for_timeout(100)
            assert request('/api/status')['locked']
            assert not errors, errors
            print('PASS: actual embedded page, low-speed joystick motion, release stop, background release, emergency stop',flush=True)
        finally:
            await browser.close()


def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--motion',action='store_true')
    args=parser.parse_args()
    try:
        api_checks()
        if args.motion: asyncio.run(browser_motion())
    finally:
        request('/api/stop','')


if __name__=='__main__':main()

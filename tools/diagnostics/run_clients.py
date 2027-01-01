# SPDX-License-Identifier: MIT
"""Attach only to dedicated, already signed-in clients. Do not persist pixels."""
import hashlib
import io
import json
import time
from urllib.parse import urlsplit

from run_console import check, Failure


def wait(test, limit, reason):
    end = time.monotonic() + limit
    while time.monotonic() < end:
        value = test()
        if value and time.monotonic() <= end:
            return value
        time.sleep(.15)
    raise Failure(reason)


class Viewer:
    opened = False

    def select(self, value):
        before = wait(self.controls, 15, 'no_controls')
        if before['listening'] != value:
            self.toggle()
        wait(lambda: (self.controls() or {}).get('listening') == value, 4, 'toggle')

    def exit(self):
        if not self.listed():
            self.back()
        wait(self.listed, 6, 'list_timeout')
        self.opened = False


# Draw only into a detached thumbnail. Some canvases discard the drawing
# buffer after presentation, so sample the live track rather than toDataURL.
SAMPLE = """
const canvas = [...document.querySelectorAll('canvas')].find(c => c.clientWidth && c.clientHeight);
if (!canvas || document.hidden) return {dynamic:false};
const audio = document.querySelector('audio,video');
const active = () => audio && !audio.paused && !audio.muted && audio.volume > 0;
const from = active() ? audio.currentTime : null;
const track = canvas.captureStream(12).getVideoTracks()[0];
if (!track) return {dynamic:false};
let reader;
try {
    reader = new MediaStreamTrackProcessor({track}).readable.getReader();
    const thumb = document.createElement('canvas');
    thumb.width = 16;
    thumb.height = 12;
    const ctx = thumb.getContext('2d', {willReadFrequently:true});
    let frames = 0, changes = 0, previous;
    const end = performance.now() + 2000;
    while (performance.now() < end) {
        const sample = await Promise.race([reader.read(), new Promise(done => setTimeout(done, 1000))]);
        if (!sample?.value) break;
        try { ctx.drawImage(sample.value, 0, 0, 16, 12); }
        finally { sample.value.close(); }
        const pixels = ctx.getImageData(0, 0, 16, 12).data;
        if (previous && pixels.some((v, i) => Math.abs(v - previous[i]) > 5)) changes++;
        previous = pixels;
        frames++;
    }
    return {frames, changes, dynamic: changes >= 2 && !document.hidden,
            playback: from !== null && active() && audio.currentTime > from ? 'clock_advanced' : 'unknown'};
} finally {
    track.stop();
    if (reader) await reader.cancel();
}
"""


class Web(Viewer):
    def __init__(self, cfg, device, stack):
        self.origin = cfg['origin']
        check(self.origin.startswith('https://'), 'origin')
        self.digest = hashlib.sha256(device.encode()).hexdigest()
        endpoint = local(cfg)
        from playwright.sync_api import sync_playwright
        browser = stack.enter_context(sync_playwright()).chromium.connect_over_cdp(endpoint, timeout=5000)
        pages = [p for c in browser.contexts for p in c.pages if p.url == self.origin + '/devices']
        check(len(pages) == 1, 'dedicated_page')
        self.tab = pages[0]

    def js(self, body):
        expr = '(async()=>{if(location.origin!==' + json.dumps(self.origin) + ')return null;\n' + body + '\n})()'
        return self.tab.evaluate(expr)

    def card(self, click):
        return self.js("""
            if (location.pathname !== '/devices' || document.hidden) return false;
            const hits = [];
            for (const card of document.querySelectorAll('.device-card-online')) {
                const id = card.innerText.match(/TIR[A-Z0-9]{9}/g);
                if (id?.length !== 1) continue;
                const digest = await crypto.subtle.digest('SHA-256', new TextEncoder().encode(id[0]));
                const hex = Array.from(new Uint8Array(digest), n=>n.toString(16).padStart(2,'0')).join('');
                if (hex === '%s') hits.push(card);
            }
            if (hits.length !== 1) return false;
            const labels = [...hits[0].querySelectorAll('.device-primary-label')]
                .filter(e => e.innerText === '实时查看');
            if (labels.length !== 1 || !labels[0].isConnected) return false;
            if (%s) labels[0].parentElement.click();
            return true;
        """ % (self.digest, json.dumps(click)))

    def listed(self):
        return self.card(False)

    def open(self):
        info = self.card(True)
        check(info, 'target')
        self.opened = True
        self.stamp = wait(self.controls, 20, 'player')['stamp']

    def controls(self):
        return self.js("""
            const text = document.querySelector('button.sound-toggle')?.innerText;
            if (location.pathname !== '/player' || !['开启声音','关闭声音'].includes(text)) return false;
            return {listening:text==='关闭声音',stamp:performance.timeOrigin};
        """)

    def toggle(self):
        check(self.js("document.querySelector('button.sound-toggle').click();return true;"), 'toggle')

    def sample(self):
        wait(self.controls, 10, 'player')
        data = self.js(SAMPLE)
        controls = self.controls()
        check(controls, 'player_lost')
        return dict(data, same_page=controls['stamp'] == self.stamp, listening=controls['listening'])

    def back(self):
        check(self.js("if(location.pathname!='/player')return false;"
                      "document.querySelector('button.back').click();return true;"), 'back')


class App(Viewer):
    """Foreground iOS simulator, existing installation and permissions."""
    def __init__(self, cfg, device, stack):
        from appium import webdriver
        from appium.options.ios import XCUITestOptions
        check(device in cfg['open'] and cfg['udid'] and cfg['bundle'], 'app_target')
        options = XCUITestOptions().load_capabilities(dict(udid=cfg['udid'], bundleId=cfg['bundle'],
                                                          noReset=True, autoLaunch=False, autoAcceptAlerts=False))
        self.driver = webdriver.Remote(local(cfg), options=options)
        stack.callback(self.driver.quit)
        self.cfg = cfg

    def get(self, key):
        check(self.driver.execute_script('mobile: activeAppInfo')['bundleId'] == self.cfg['bundle'], 'foreground')
        found = [e for e in self.driver.find_elements('xpath', self.cfg[key]) if e.is_displayed()]
        check(len(found) <= 1, 'ambiguous')
        return found[0] if found else None

    def require(self, key):
        node = self.get(key)
        check(node, 'missing_' + key)
        return node

    def listed(self):
        return self.get('open') and not self.get('player')

    def open(self):
        check(self.listed(), 'list')
        self.require('open').click()
        self.opened = True
        self.stamp = wait(lambda: self.get('player'), 25, 'player').id

    def controls(self):
        on, off = self.get('on'), self.get('off')
        if bool(on) != bool(off):
            return dict(listening=bool(on))

    def toggle(self):
        node = self.get('on') or self.get('off')
        check(node, 'no_controls')
        node.click()

    def sample(self):
        from PIL import Image, ImageChops
        wait(lambda: self.get('connected'), 20, 'not_connected')
        previous, changes = None, 0
        for _ in range(6):
            with Image.open(io.BytesIO(self.require('surface').screenshot_as_png)) as image:
                if 'crop' in self.cfg:
                    x, y, right, bottom = self.cfg['crop']
                    check(0 <= x < right <= 1 and 0 <= y < bottom <= 1, 'crop')
                    image = image.crop((x*image.width, y*image.height, right*image.width, bottom*image.height))
                thumb = image.convert('L').resize((32, 24))
            if previous and ImageChops.difference(thumb, previous).getextrema()[1] > 5:
                changes += 1
            previous = thumb
            time.sleep(.4)
        player = self.require('player')
        controls = self.controls()
        check(controls, 'no_controls')
        return dict(dynamic=changes >= 2, changes=changes, same_page=player.id == self.stamp,
                    listening=controls['listening'], playback='unknown')

    def back(self):
        check(self.get('player'), 'player_lost')
        self.require('back').click()


def local(cfg):
    url = urlsplit(cfg.get('endpoint', ''))
    check(url.scheme == 'http' and url.hostname == '127.0.0.1' and url.port, 'local_only')
    return cfg['endpoint']


def connect_client(channel, cfg, device, stack):
    return (Web if channel == 'web' else App)(cfg, device, stack)

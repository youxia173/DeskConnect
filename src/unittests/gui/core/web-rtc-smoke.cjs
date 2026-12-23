// SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
// Use a release ScreenShareTests next to deskconnect-rtc and its codec libraries.
// Only synthetic frames and tones on loopback. No desktop or sound device is captured.
const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const os = require('node:os');
const { spawn } = require('node:child_process');
const { setTimeout: wait } = require('node:timers/promises');
const { chromium } = require('playwright-core');

async function main() {
  const exe = path.resolve(process.argv[2]);
  const ui = process.argv.includes('--ui');
  const mixed = !process.argv.includes('--rtc-only');
  const entry = ui ? 'url.txt' : 'invite.txt';
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'deskconnect-rtc-'));
  const file = name => path.join(dir, name);
  const enable = name => fs.writeFileSync(file(name), '');
  const disable = name => fs.unlinkSync(file(name));
  const fixture = spawn(exe, [ui ? 'webDialog' : 'webFixture', '-o', 'log.txt,txt'], {
    cwd: dir, windowsHide: true,
    env: { ...process.env, QT_QPA_PLATFORM: 'offscreen', [ui ? 'DC_WEB_UI_DIR' : 'DC_WEB_TEST_DIR']: dir, XDG_SESSION_TYPE: 'offscreen' }
  });
  const exit = new Promise((resolve, reject) => {
    fixture.on('exit', resolve);
    fixture.on('error', reject);
  });
  let browser;
  const issues = [];
  try {
    for (let n = 0; n < 100 && !fs.existsSync(file(entry)); ++n) await wait(50);
    const url = fs.readFileSync(file(entry), 'utf8');
    if (ui) assert.match(url, /^http:\/\/127\.0\.0\.1:\d+$/);
    else assert.match(url, /^http:\/\/127\.0\.0\.1:\d+\/#join=[0-9a-f]{32}$/);
    const channel = process.env.DC_BROWSER || (process.platform === 'win32' ? 'msedge' : 'chrome');
    browser = await chromium.launch({ channel, headless: true });
    const join = async (width, mode) => {
      const p = await browser.newPage({ viewport: { width, height: 740 } });
      p.setDefaultTimeout(9000);
      p.on('pageerror', error => issues.push(error.message));
      if (mode === 'legacy')
        await p.addInitScript(() => Object.defineProperty(window, 'RTCPeerConnection', { value: undefined }));
      if (mode === 'fail')
        await p.addInitScript(() => {
          RTCPeerConnection.prototype.setRemoteDescription = async () => { throw Error('intentional SDP failure'); };
        });
      await p.goto(url);
      assert.equal(new URL(p.url()).hash, '');
      if (ui) {
        await p.fill('#code', 'abcdef');
        await p.click('#go');
      }
      return p;
    };
    async function playing(p, mode) {
      await p.waitForFunction(m => $('state').textContent.startsWith(m) && $('latency').textContent.includes('ms'), mode);
      if (mode === 'WebRTC') {
        await p.waitForFunction(() => live.videoWidth === 2560 && live.videoHeight === 1440 && $('state').textContent.includes('FPS'));
        assert.equal(await p.evaluate(() => controller.pc.getSenders().some(sender => sender.track)), false);
      } else {
        await p.waitForFunction(() => !controller.pc && canvas.width === 2560 && !canvas.hidden);
      }
      assert.equal(await p.evaluate(() => document.documentElement.scrollWidth > innerWidth), false);
      console.log(await p.locator('#state').innerText(), await p.locator('#latency').innerText());
    }
    async function tone(p) {
      await p.click('#sound');
      await p.waitForFunction(() => audio && audio.state === 'running' && controller.audioSource);
      await p.evaluate(() => {
        window.analyser = audio.createAnalyser();
        analyser.fftSize = 4096;
        analyser.smoothingTimeConstant = 0;
        controller.audioSource.connect(analyser);
      });
      await p.waitForFunction(() => {
        const data = new Float32Array(analyser.frequencyBinCount);
        analyser.getFloatFrequencyData(data);
        const peak = Math.max(...data);
        const hz = data.indexOf(peak) * audio.sampleRate / analyser.fftSize;
        return peak > -55 && Math.abs(hz - 440) < 16;
      });
    }
    const stats = p => p.evaluate(async () => {
      const inbound = [...(await controller.pc.getStats()).values()].filter(s => s.type === 'inbound-rtp');
      return [inbound.find(s => s.kind === 'video').framesDecoded, inbound.find(s => s.kind === 'audio').packetsReceived];
    });

    if (ui) {
      const viewers = await Promise.all(Array.from({ length: 8 }, (_, i) => join(620, mixed && i === 7 ? 'legacy' : 'rtc')));
      await Promise.all(viewers.map((p, i) => p.waitForFunction(legacy => {
        const visible = legacy ? !$('video').hidden : !$('live').hidden;
        return visible && $('state').textContent.startsWith(legacy ? 'JPEG' : 'WebRTC') &&
          $('latency').textContent.includes('ms') && $('state').textContent.includes('FPS');
      }, mixed && i === 7)));
      const ninth = await join(620);
      await ninth.waitForFunction(() => $('msg').textContent.includes('人数已满'));
      console.log('Hidden sharing dialog:', mixed ? '7 WebRTC + 1 JPEG' : '8 WebRTC', 'ninth refused');
      const decoded = p => p.evaluate(async () => [...(await controller.pc.getStats()).values()]
        .find(s => s.type === 'inbound-rtp' && s.kind === 'video').framesDecoded);
      const rtc = viewers.slice(0, mixed ? 7 : 8);
      const before = await Promise.all(rtc.map(decoded));
      await wait(1200);
      const after = await Promise.all(rtc.map(decoded));
      assert.ok(after.every((count, i) => count > before[i]));
      console.log('Decoded per viewer in 1.2 s:', after.map((count, i) => count - before[i]).join(', '));
      await viewers[0].click('#leave');
      await ninth.fill('#code', 'abcdef');
      await ninth.click('#go');
      await ninth.waitForFunction(() => controller?.showRTC && live.videoWidth);
      enable('done');
      await Promise.all([...viewers, ninth].map(p => p.waitForFunction(() => !controller)));
      assert.deepEqual(issues, []);
      console.log('Released slot reused and all viewers disconnected on Stop');
      return;
    }

    enable('silent');
    const a = await join(390);
    await playing(a, 'WebRTC');
    assert.equal(await a.locator('#sound').isDisabled(), true);
    await a.click('#zoom');
    assert.equal(await a.evaluate(() => $('viewport').scrollWidth >= live.videoWidth), true);
    await a.click('#zoom');
    disable('silent');
    await tone(a);
    const [b, legacy, fail] = await Promise.all([join(1280), join(640, 'legacy'), join(960, 'fail')]);
    await Promise.all([playing(b, 'WebRTC'), playing(legacy, 'JPEG'), playing(fail, 'JPEG')]);
    await tone(b);
    await legacy.click('#sound');
    await legacy.waitForFunction(() => audio && nextTime > audio.currentTime);
    console.log('Two decoded 440 Hz tracks plus JPEG/PCM and failed negotiation OK');
    enable('mute');
    await a.waitForFunction(() => soundState === 3 && !audio);
    await wait(400);
    const muted = await stats(a), unaffected = await stats(b);
    await wait(650);
    const next = await stats(a), other = await stats(b);
    assert.equal(next[1], muted[1]);
    assert.ok(next[0] > muted[0] && other[0] > unaffected[0] && other[1] > unaffected[1]);
    disable('mute');
    await tone(a);
    console.log('Single-viewer mute, unmute and independent playback OK');
    enable('smooth');
    await Promise.all([a, b].map(p => p.waitForFunction(() => live.videoWidth === 1280 && live.videoHeight === 720)));
    disable('smooth');
    await Promise.all([a, b].map(p => p.waitForFunction(() => live.videoWidth === 2560)));
    await a.click('#leave');
    assert.equal(await a.locator('#latency').isVisible(), false);
    await a.fill('#code', '123456');
    await a.click('#go');
    await playing(a, 'WebRTC');
    console.log('Resolution switch and PIN rejoin OK');
    enable('fallback');
    await Promise.all([playing(a, 'JPEG'), playing(b, 'JPEG')]);
    await b.waitForFunction(() => audio && nextTime > audio.currentTime);
    enable('ban');
    await Promise.all([a, b, legacy, fail].map(p => p.waitForFunction(() => !controller && !$('entry').hidden)));
    await b.fill('#code', '123456');
    await b.click('#go');
    await b.waitForFunction(() => $('msg').textContent.includes('无法加入'));
    assert.deepEqual(issues, []);
    console.log('Server fallback with PCM, disconnect and IP block OK');
  } catch (e) {
    if (browser) for (const context of browser.contexts()) for (const p of context.pages())
      console.error(await p.evaluate(() => [$('state').textContent, $('sound').textContent, $('msg').textContent]).catch(() => 'closed'));
    console.error('Fixture logs:', dir, issues);
    throw e;
  } finally {
    enable('done');
    if (browser) await browser.close();
    const status = await exit;
    assert.equal(status, 0, 'Web share fixture failed: ' + dir);
    const log = fs.readFileSync(file('log.txt'), 'utf8');
    assert.ok(!log.includes('QProcess: Destroyed while process'), 'Helper was not reaped: ' + dir);
  }
}

main().catch(error => { console.error(error); process.exitCode = 1; });

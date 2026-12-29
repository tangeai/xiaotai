// SPDX-License-Identifier: MIT
// Replaces legacy: tests/regression/test_native_wifi_maintenance.py
'use strict';

const assert = require('assert').strict;
const fs = require('fs');
const path = require('path');
const {TextEncoder} = require('util');
const vm = require('vm');

const html = fs.readFileSync(path.join(__dirname, '../web/setup.html'), 'utf8');
const script = /<script>([\s\S]*?)<\/script>/.exec(html)[1];

function portal(transactions, branding) {
  const elements = new Map();
  const submissions = [];
  const polls = [];
  let clock = 0;
  let replies = [];
  const get = id => {
    if (!elements.has(id)) {
      elements.set(id, {
        hidden: ['form', 'message', 'complete'].includes(id), disabled: false, value: '',
        classList: {toggle() {}}, firstElementChild: {classList: {toggle() {}}},
        addEventListener(event, fn) { this[event] = fn; },
        replaceChildren() {}, setAttribute() {}, scrollIntoView() {}, focus() {},
      });
    }
    return elements.get(id);
  };

  vm.runInNewContext(script, {
    document: {getElementById: get},
    // File preview registers the real handlers without loading the network list.
    location: branding ? {protocol: 'http:', host: '192.168.6.1'} : {protocol: 'file:'},
    AbortController: class {
      constructor() { this.signal = {}; }
      abort() {}
    },
    TextEncoder,
    matchMedia: () => ({matches: true}),
    Date: {now: () => clock},
    setTimeout(fn, ms) {
      return setImmediate(() => {
        clock += ms;
        fn();
      });
    },
    clearTimeout: clearImmediate,
    async fetch(route, options) {
      let body;
      if (route === '/api/branding') {
        assert.equal(options.method || 'GET', 'GET');
        return branding();
      }
      if (route === '/api/wifi/networks') body = {networks: [], state: 'ready'};
      else if (route === '/api/wifi/scan') body = {accepted: true};
      else if (route === '/api/wifi') {
        assert.equal(options.method, 'POST');
        const transaction = transactions[submissions.length];
        submissions.push(JSON.parse(options.body).ssid);
        assert(transaction);
        replies = transaction.slice();
        body = {accepted: true, verify: true, restart: true};
      } else {
        assert.equal(route, '/api/wifi/status');
        body = replies.shift();
        assert(body);
        const visible = get('message');
        polls.push({hidden: visible.hidden, text: visible.textContent});
      }
      return {ok: true, status: 200, text: async () => JSON.stringify(body)};
    },
  }, {filename: 'setup.html'});

  const submit = () => get('form').submit({preventDefault() {}});
  async function enter(ssid) {
    get('manual').click();
    get('ssid').value = ssid;
    get('password').value = 'synthetic-pass';
    await submit();
  }
  return {get, enter, submit, submissions, polls};
}

function checkFailure(page, message) {
  assert.equal(page.get('message').hidden, false);
  assert.equal(page.get('message').textContent, message);
  assert.equal(page.get('form').hidden, false);
  assert.equal(page.get('submit').disabled, false);
  assert.equal(page.get('complete').hidden, true);
}

async function main() {
  const branded = portal([[{state: 'done'}]], () => ({
    ok: true, text: async () => JSON.stringify({display_name: '门铃', portal: {
      title: '<img src=x>', subtitle: '连接 Wi-Fi', footer: 'A & B',
    }}),
  }));
  await new Promise(setImmediate);
  assert.equal(branded.get('display-name').textContent, '门铃');
  assert.equal(branded.get('display-name').hidden, false);
  assert.equal(branded.get('page-title').textContent, '<img src=x>');
  assert.equal(branded.get('heading').textContent, '<img src=x>');
  assert.equal(branded.get('subtitle').textContent, '连接 Wi-Fi');
  assert.equal(branded.get('footer').textContent, 'A & B');
  await branded.enter('test-ap');
  assert.match(branded.get('complete-next').textContent, /^门铃已连接/);
  const defaults = portal([[{state: 'done', restart: true}]], () => ({
    ok: true, text: async () => JSON.stringify({display_name: '小钛', portal: {
      title: '小钛 Wi-Fi 配网', subtitle: '连接网络，让小钛上线', footer: '支持 2.4 GHz Wi-Fi',
    }}),
  }));
  await new Promise(setImmediate);
  assert.equal(defaults.get('heading').textContent, '小钛 Wi-Fi 配网');
  assert.equal(defaults.get('display-name').hidden, true);
  await defaults.enter('test-ap');
  assert.equal(defaults.get('complete-next').textContent, '小钛正在重启并连接 Wi-Fi，请在设备屏幕上查看联网状态。');

  for (const reply of [() => { throw Error('offline'); }, () => ({ok: false}),
                       () => ({ok: true, text: async () => '{'}),
                       () => ({ok: true, text: async () => '{"portal":{"title":1,"footer":""}}'})]) {
    const fallback = portal([[{state: 'done'}]], reply);
    await new Promise(setImmediate);
    assert.equal(fallback.get('heading').textContent, undefined);
    assert.equal(fallback.get('footer').textContent, undefined);
    await fallback.enter('test-ap');
    assert.match(fallback.get('complete-next').textContent, /^设备已连接/);
  }

  const verifying = {state: 'verifying'};
  const page = portal([
    [verifying, {state: 'rejected', error: 'timeout'}],
    [verifying, {state: 'storing'}, {state: 'done', restart: true}],
  ]);
  await page.enter('synthetic-ap');
  checkFailure(page, '连接网络超时，请检查信号和密码后重试。');
  await page.enter('replacement-ap');
  assert.deepEqual(page.polls[0], {hidden: false, text: '设备正在验证网络，请稍等。'});
  assert.deepEqual(page.polls[4], {hidden: false, text: '设备正在保存网络，请稍等。'});
  assert.equal(page.get('complete').hidden, false);
  assert.equal(page.get('form').hidden, true);
  assert.equal(page.get('picker').hidden, true);
  assert.equal(page.get('complete-next').textContent, '设备正在重启并连接 Wi-Fi，请在设备屏幕上查看联网状态。');
  assert.equal(page.get('password').value, '');
  await page.submit();
  assert.deepEqual(page.submissions, ['synthetic-ap', 'replacement-ap']);
  console.log('net_page_ui: verifying, timeout/refill, saving, success, no duplicate POST');

  // The device stores again by itself: the page keeps waiting and ends in success.
  const storage = portal([[verifying, {state: 'store_failed', error: 'storage'}, {state: 'store_failed', error: 'storage'},
                           {state: 'done', restart: true}]]);
  await storage.enter('synthetic-ap');
  assert.deepEqual(storage.polls[2], {hidden: false, text: '设备暂时没能保存网络，正在自动重试，请稍等。'});
  assert.equal(storage.get('complete').hidden, false);
  assert.equal(storage.get('form').hidden, true);
  assert.deepEqual(storage.submissions, ['synthetic-ap']);
  console.log('net_page_ui: storage failure shown while the device retries, then success, no duplicate POST');

  // Provisioning started over on the device: the form unlocks at once and takes the next submission.
  const restarted = portal([
    [verifying, {state: 'store_failed', error: 'storage'}, {state: 'open', error: 'none'}],
    [{state: 'done', restart: true}],
  ]);
  await restarted.enter('synthetic-ap');
  checkFailure(restarted, '设备已重新开始配网，刚才填写的网络没有保存，请重新提交。');
  assert.equal(restarted.polls.length, 3);
  await restarted.enter('replacement-ap');
  assert.equal(restarted.get('complete').hidden, false);
  assert.deepEqual(restarted.submissions, ['synthetic-ap', 'replacement-ap']);

  // Storage stays broken for the whole wait: say so instead of blaming the hotspot.
  const broken = portal([[verifying, ...Array(60).fill({state: 'store_failed', error: 'storage'})]]);
  await broken.enter('synthetic-ap');
  checkFailure(broken, '设备一直没能保存网络，仍在自动重试。请查看设备屏幕；若仍未联网，请在设备上重新配网。');
  console.log('net_page_ui: started over on the device, storage broken for the whole wait: both unlock the form');
}

main().catch(error => { console.error(error); process.exitCode = 1; });

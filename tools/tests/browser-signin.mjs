// SPDX-License-Identifier: GPL-2.0-or-later
// The stop before boot for signing in (decision 38), in Chromium. The platform is played by
// this test: through the DevTools protocol it answers /api/me and /auth/login itself, so no
// platform has to run. Without a platform there is no question; with one and nobody signed
// in, the page asks before the machine starts. Needs `make B=B dist` first, as every script
// of tools/browser.mjs does (`make test` does not build dist).
//   node tools/browser.mjs --build=B --query='scale=1&nostore' --script=tools/tests/browser-signin.mjs
let checks = 0, failed = 0;
const check = (name, ok, extra = '') => { checks++; if (!ok) failed++; console.log(`  ${ok ? 'ok  ' : 'FAIL'}  ${name}${extra ? '  ' + extra : ''}`); };
const until = async (fn, ms = 20000) => { const t0 = Date.now(); while (Date.now() - t0 < ms) { try { if (await fn()) return true; } catch {} await new Promise((r) => setTimeout(r, 200)); } return false; };

export default async (t) => {
  const booted = () => t.eval('!!window.ucos');
  const asking = () => t.eval('window.ucosSignIn === true && !window.ucos && !!document.getElementById("signin")');
  const pageLog = () => t.eval('document.getElementById("log").textContent');
  const here = await t.eval('location.href');
  const reload = async () => { await t.cdp('Page.navigate', { url: here }); await t.sleep(300); };
  // a real click in the middle of a button
  const press = async (id) => {
    const r = await t.eval(`(() => { const b = document.getElementById(${JSON.stringify(id)}).getBoundingClientRect(); return [b.x + b.width / 2, b.y + b.height / 2]; })()`);
    await t.click(Math.round(r[0]), Math.round(r[1]));
  };

  // 1. no platform: the tool's own file server answers /api/me with 404
  check('without a platform the system boots with no question', await until(booted) && (await t.eval('window.ucosSignIn')) === undefined && (await t.eval('window.ucosPlatform')) === null);

  // from here on the test is the platform
  let signedIn = false;
  const seen = [];
  const b64 = (s) => Buffer.from(s).toString('base64');
  t.on('Fetch.requestPaused', (p) => {
    const path = new URL(p.request.url).pathname;
    seen.push(path);
    if (path === '/api/me') {
      const me = signedIn ? { signed_in: true, login: 'tester', member: false, admin: false } : { signed_in: false };
      t.cdp('Fetch.fulfillRequest', { requestId: p.requestId, responseCode: 200, responseHeaders: [{ name: 'content-type', value: 'application/json' }], body: b64(JSON.stringify(me)) });
    } else if (path === '/auth/login') { // the provider answers at once, the platform sends the browser back
      signedIn = true;
      t.cdp('Fetch.fulfillRequest', { requestId: p.requestId, responseCode: 302, responseHeaders: [{ name: 'location', value: '/' + new URL(here).search }], body: '' });
    } else t.cdp('Fetch.continueRequest', { requestId: p.requestId });
  });
  await t.cdp('Fetch.enable', { patterns: [{ urlPattern: '*/api/me' }, { urlPattern: '*/auth/login' }] });

  // 2. a platform, nobody signed in: the question, and no machine behind it
  await reload();
  check('nobody signed in: the page asks before booting', await until(asking, 8000));
  const text = await t.eval('document.getElementById("signin").innerText');
  check('it says so, with the two buttons', /You are not signed in\./.test(text) && /Sign in/.test(text) && /Continue without/.test(text), JSON.stringify(text));
  check('the keyboard is on "Sign in"', (await t.eval('document.activeElement && document.activeElement.id')) === 'signin-go');
  await t.shot('signin-01-question');
  await t.sleep(2500);
  check('2.5 s later it still asks (no boot behind the question)', await asking());
  check('the kernel and the image were fetched meanwhile', ['kernel.wasm', 'initrd.tar.gz'].every((f) => t.requests.filter((r) => r.url.endsWith('/' + f) && r.status === 200).length >= 2));

  // 3. "Continue without": the machine starts, signed out
  let from = t.log.length;
  await press('signin-skip');
  check('"Continue without" boots', await until(booted) && !(await t.eval('!!document.getElementById("signin")')) && (await t.eval('window.ucosSignIn')) === false);
  check('...signed out', (await t.eval('window.ucosPlatform.signed_in')) === false && /platform: not signed in/.test(await pageLog()));
  check('the keys go to the screen again', (await t.eval('document.activeElement && document.activeElement.id')) === 'screen');
  check('nobody went to the sign-in page', !seen.includes('/auth/login'));

  // 4. the choice is not kept: the next visit asks again; "Sign in" goes to the platform and comes back
  await reload();
  check('the next visit asks again', await until(asking, 8000));
  await press('signin-go');
  check('"Sign in" goes to /auth/login', await until(() => seen.includes('/auth/login'), 5000));
  check('back from the platform the system boots with no question', await until(booted) && (await t.eval('window.ucosSignIn')) === undefined);
  const said = (/platform: [^\n]*/.exec(await pageLog()) || [''])[0];
  check('...signed in', (await t.eval('window.ucosPlatform.signed_in')) === true && /signed in as tester/.test(said), said);
  check('the address is the OS again', (await t.eval('location.pathname')) === '/', await t.eval('location.href'));
  await t.shot('signin-02-signed-in');

  // 5. signed in: a later visit does not ask
  await reload();
  check('signed in, the next visit boots with no question', await until(booted) && (await t.eval('window.ucosSignIn')) === undefined);

  console.log(`browser-signin: ${checks - failed} passed, ${failed} failed`);
  if (failed) throw new Error('browser-signin failed');
};

// SPDX-License-Identifier: GPL-2.0-or-later
// Backup and restore (Ctrl+Alt+B, boot/settings.mjs) in a real browser: a system backup and
// a settings backup are made, refused with a wrong password or a changed byte, and restored.
//   make B=build dist && node tools/browser.mjs --build=build --script=tools/tests/browser-backup.mjs
// Not with ?reset: the page reloads itself after a restore, and ?reset would empty the store again.
// A download is caught in the page (URL.createObjectURL) and a restore gets its file through
// the form's file input; the questions the page asks (confirm) are answered here.
// Programs write their results to /dev/console, which reaches the page's console (t.log).
export default async (t) => {
  let checks = 0, failed = 0;
  const check = (name, ok, extra = '') => { checks++; if (!ok) failed++; console.log(`  ${ok ? 'ok  ' : 'FAIL'}  ${name}${extra ? '  ' + extra : ''}`); };
  let from = 0; /* t.log only grows: search what came after the last mark */
  const mark = () => { from = t.log.length; };
  const waitFor = async (re, ms) => { const end = Date.now() + ms; while (Date.now() < end) { const m = re.exec(t.log.slice(from)); if (m) return m; await t.sleep(200); } return null; };
  const PW = 'a password of some length';
  const status = () => t.eval('document.querySelector("#settings-backup output").textContent');
  // after every load: catch downloads, answer the page's questions
  const hook = (yes) => t.eval(`(() => {
    window.__blob = null; window.__asked = 0;
    const make = URL.createObjectURL;
    URL.createObjectURL = (b) => { window.__blob = b; return make.call(URL, b); };
    HTMLAnchorElement.prototype.click = function () {};
    window.confirm = () => { window.__asked++; return ${yes ? 'true' : 'false'}; };
  })()`);
  const open = async () => {
    if (await t.eval('document.getElementById("settings-backup").open')) return;
    await t.eval(`dispatchEvent(new KeyboardEvent('keydown', { ctrlKey: true, altKey: true, code: 'KeyB', key: 'b', cancelable: true }))`);
    await t.sleep(200);
  };
  const close = () => t.eval('document.getElementById("settings-backup").close()');
  // press one of the form's buttons and wait until the page is no longer busy
  const press = async (button, password, file = null) => {
    await open();
    await t.eval(`(() => {
      const f = document.querySelector('#settings-backup form');
      f.elements.password.value = ${JSON.stringify(password)};
      const b64 = ${JSON.stringify(file ? file.toString('base64') : '')};
      if (b64) { const d = new DataTransfer(); d.items.add(new File([Uint8Array.from(atob(b64), (c) => c.charCodeAt(0))], 'x.ucosbak')); f.elements.backup.files = d.files; }
      f.querySelector('button[value=${button}]').click();
    })()`);
    for (let i = 0; i < 150; i++) {
      await t.sleep(200);
      let busy;
      try { busy = await t.eval('document.querySelector("#settings-backup form").elements.close.disabled'); } catch { return; } // the page reloads after a restore
      if (!busy) return;
    }
  };
  const download = async () => Buffer.from(await t.eval(`(async () => {
    if (!window.__blob) return '';
    const u = new Uint8Array(await window.__blob.arrayBuffer());
    let s = '';
    for (let i = 0; i < u.length; i += 0x8000) s += String.fromCharCode(...u.subarray(i, i + 0x8000));
    window.__blob = null;
    return btoa(s);
  })()`), 'base64');
  const sh = async (line, re, ms = 15000) => { mark(); await t.type(line + '\n'); return waitFor(re, ms); };

  await t.sleep(4500);
  await hook(false);
  let m = await sh('echo file-one > /home/user/bk.txt; echo "# kept-line" >> /home/user/.config/fetch/fetch.uconf; sync; echo wrote-1 > /dev/console', /wrote-1/);
  check('a file and a settings line are written', !!m);

  // ---- exports ----
  await open();
  check('Ctrl+Alt+B opens the dialog', await t.eval('document.getElementById("settings-backup").open'));
  await press('system', 'short');
  check('a short password is refused', /at least 12 characters/.test(await status()), await status());
  await press('system', PW);
  const system = await download();
  check('a system backup is made', /System backup downloaded/.test(await status()) && system.length > 100 && system.subarray(0, 8).toString() === 'UCOSSYS1', `${system.length} bytes, "${await status()}"`);
  await press('export', PW);
  const settings = await download();
  check('a settings backup is made', /Settings backup downloaded/.test(await status()) && settings.length > 100 && settings.subarray(0, 8).toString() === 'UCOSSET1', `${settings.length} bytes, "${await status()}"`);
  check('neither holds the file\'s text in the clear', !system.includes('file-one') && !settings.includes('kept-line'));
  await close();

  // ---- change what is saved, then the refusals ----
  m = await sh('echo file-two > /home/user/bk.txt; echo extra > /home/user/extra.txt; grep -v kept-line /home/user/.config/fetch/fetch.uconf > /tmp/f; cp /tmp/f /home/user/.config/fetch/fetch.uconf; sync; echo wrote-2 > /dev/console', /wrote-2/);
  check('the file and the settings are changed', !!m);
  await press('import', 'not the right password', system);
  check('a wrong password is refused', /Incorrect password or damaged backup/.test(await status()) && !(await t.eval('window.__asked')), await status());
  const bad = Buffer.from(system); bad[bad.length - 20] ^= 1;
  await press('import', PW, bad);
  check('a system backup with one byte changed is refused', /Incorrect password or damaged backup/.test(await status()) && !(await t.eval('window.__asked')), await status());
  const bad2 = Buffer.from(settings); bad2[40] ^= 1;
  await press('import', PW, bad2);
  check('a settings backup with one byte changed is refused', /Incorrect password or damaged backup/.test(await status()), await status());
  await press('import', PW, Buffer.from('not a backup at all, only some text that is long enough'));
  check('a file that is not a backup is refused', /Unsupported backup format/.test(await status()), await status());
  await press('import', PW, system);
  check('the page asks before it replaces the saved system, and "no" changes nothing', (await t.eval('window.__asked')) === 1 && /Import canceled/.test(await status()), await status());
  await close();
  m = await sh('cat /home/user/bk.txt > /dev/console', /file-(one|two)/);
  check('after the refusals the file is unchanged', m && m[1] === 'two', m ? m[0] : 'no output');

  // ---- a settings restore that fails halfway leaves no decrypted settings in the kernel ----
  // The kernel has no buffer for the third file: the two already filled must be cleared.
  await t.eval(`(() => {
    const k = window.ucos.k; window.__lent = []; window.__realK = k;
    window.ucos.k = Object.create(k, { settings_write_buffer: { value: (slot) => {
      if (window.__lent.length >= 2) return 0;
      const p = k.settings_write_buffer(slot); window.__lent.push(p); return p;
    } } });
  })()`);
  await hook(true);
  await press('import', PW, settings);
  const left = await t.eval(`(() => {
    const k = window.__realK; window.ucos.k = k;
    // past the first 64 bytes, which the kernel's allocator may use in a freed block
    return window.__lent.map((p) => new Uint8Array(k.memory.buffer, p + 64, 4096).some((b) => b)).join(',');
  })()`);
  check('a settings restore without memory for every file is refused', /Not enough memory/.test(await status()), await status());
  check('and the buffers already filled are cleared', left === 'false,false', left);
  await close();

  // ---- settings restore ----
  await hook(true);
  mark();
  await press('import', PW, settings);
  await t.sleep(5000); // the page reloads
  await hook(true);
  m = await sh('grep -c kept-line /home/user/.config/fetch/fetch.uconf > /dev/console; cat /home/user/bk.txt > /dev/console', /file-(one|two)/);
  const kept = /(^|\n)1\n/.test(t.log.slice(from));
  check('a settings restore brings the settings line back', kept, t.log.slice(from).trim().split('\n').slice(-3).join(' | '));
  check('and leaves other files alone', m && m[1] === 'two', m ? m[0] : 'no output');

  // ---- system restore ----
  mark();
  await press('import', PW, system);
  await t.sleep(5000); // the page reloads
  m = await sh('cat /home/user/bk.txt > /dev/console; ls /home/user/extra.txt > /dev/console 2>&1; echo listed > /dev/console', /listed/);
  const out = t.log.slice(from);
  check('a system restore brings the file back as it was', /file-one/.test(out) && !/file-two/.test(out), out.trim().split('\n').slice(-4).join(' | '));
  check('and a file made after the backup is gone', /No such file|not found|cannot access/i.test(out), out.trim().split('\n').slice(-4).join(' | '));
  check('no exception in the page', !/\[page exception\]/.test(t.log), (/\[page exception\][^\n]*/.exec(t.log) || [''])[0]);
  console.log(`browser-backup: ${checks} checks, ${failed} failed`);
};

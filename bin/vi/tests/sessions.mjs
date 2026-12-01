// SPDX-License-Identifier: GPL-2.0-or-later
// Three editing sessions typed into vi in a terminal of the desktop; the saved files must be
// byte for byte what vi wrote for the same keys on 2026-12-01, before and after its lines
// changed how they keep their text. A different checksum means an edit, an undo or a redo
// now gives another file. Run:
//   node tools/shot.mjs --build=build-NAME --quiet --script=bin/vi/tests/sessions.mjs
let pass = 0, fail = 0;
function check(name, cond, detail = '') {
  if (cond) pass++; else fail++;
  console.error(`[test] ${cond ? 'ok  ' : 'FAIL'} ${name}${!cond && detail ? '  (' + detail + ')' : ''}`);
}
const WANT = { '/tmp/t': 'eaef050cd39eb3a745948683253114b7', '/tmp/u': '181528b0e2bfbfb4db676a287fcba7fb', '/tmp/n': '4169df3d86b765423b22d437d25cf37c' };
export default async (t) => {
  const esc = async () => { await t.tap('Escape'); await t.sleep(150); };
  const ty = async (s) => { await t.type(s); await t.sleep(250); };
  await t.sleep(2500);
  // 1: a 3,000-line file, edits of many kinds, undo and redo
  await ty('seq 1 3000 > /tmp/t\n'); await ty('vi /tmp/t\n'); await t.sleep(600);
  await ty(':%s/$/x/\n'); await ty('ggAend'); await esc(); await ty('Istart '); await esc();
  await ty('jddjJyypx'); await ty(':20\n'); await ty('Oa new line here'); await esc();
  await ty('10Gcwchanged'); await esc(); await ty(':3,5d\n'); await ty('uu'); await t.tap('KeyR', { ctrl: true }); await t.sleep(150);
  await ty('Go'); await esc(); await ty('ithe last line, made long by typing more and more text into it, and then some more of it'); await esc();
  await ty('0d5l'); await ty(':g/7x/d\n'); await ty(':wq\n'); await t.sleep(500);
  // 2: 200,000 lines, a change on every line, undo and redo of it, delete everything and undo
  await ty('seq 1 200000 > /tmp/u\n'); await t.sleep(1500); await ty('vi /tmp/u\n'); await t.sleep(2500);
  await ty(':%s/1/one/\n'); await t.sleep(2500); await ty(':1000,1500d\n'); await ty('uu'); await t.sleep(1500);
  await t.tap('KeyR', { ctrl: true }); await t.sleep(1500); await t.tap('KeyR', { ctrl: true }); await t.sleep(500);
  await ty('GAz'); await esc(); await ty('ggdG'); await t.sleep(500); await ty('u'); await t.sleep(1500); await ty(':wq\n'); await t.sleep(2500);
  // 3: a new file, yanks, puts, a repeated change, joins
  await ty('vi /tmp/n\n'); await t.sleep(600); await ty('ihello'); await esc(); await ty('yyppp3Aabc'); await esc();
  await ty(':%s/l/LL/g\n'); await ty(':2\n'); await ty('ddPjJ.'); await ty('ohello world'); await esc(); await ty('0cwgoodbye'); await esc(); await ty('u'); await t.tap('KeyR', { ctrl: true }); await t.sleep(150);
  await ty(':wq\n'); await t.sleep(500);
  await ty('md5sum /tmp/t /tmp/u /tmp/n > /dev/console\n'); await t.sleep(3000);
  const sum = (f) => (new RegExp('([0-9a-f]{32})  ' + f).exec(t.log) || [])[1];
  check('3,000 lines: substitute, append, insert, delete, join, put, change, undo, redo, :g', sum('/tmp/t') === WANT['/tmp/t'], sum('/tmp/t'));
  check('200,000 lines: a change on every line, undo and redo, delete all and undo', sum('/tmp/u') === WANT['/tmp/u'], sum('/tmp/u'));
  check('a new file: yank, put, repeat, join, change word, undo, redo', sum('/tmp/n') === WANT['/tmp/n'], sum('/tmp/n'));
  console.error(`[test] vi sessions: ${pass + fail} checks, ${pass} passed, ${fail} failed`);
  if (fail) process.exitCode = 1;
};

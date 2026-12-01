// SPDX-License-Identifier: GPL-2.0-or-later
// Persistence, host half. The kernel (kernel/store.c) decides what to store and hands over
// batches of key/value operations; this file writes each batch to storage as one atomic
// transaction, fetches file contents when the kernel asks, and loads the stored records at
// boot. Two backends behind one interface:
//   idb   the browser: IndexedDB, one transaction per batch (atomic by the browser)
//   file  Node: one append-only log file; a batch counts only once its commit record is
//         written, so a crash at any moment leaves the last complete batch
// Nothing here runs on the system call path: the kernel calls store_kick once when
// changes start to pile up, and the drain runs later from the event loop.

const SCHEMA = 2; // must match STORE_SCHEMA in kernel/store.c (2: packed times)
const DELAY_MS = 500;            // write-behind: how long changes may wait when nobody asked
const OP_PUT = 1, OP_DEL = 2, OP_DELRANGE = 3;

// Walk the operations of a batch (after its 12-byte header) or of a log record.
function* ops(b, off = 0, end = b.length) {
  const dv = new DataView(b.buffer, b.byteOffset, b.byteLength);
  while (off < end) {
    const op = b[off], kl = dv.getUint16(off + 1, true);
    const key = b.subarray(off + 3, off + 3 + kl);
    off += 3 + kl;
    if (op === OP_PUT) { const vl = dv.getUint32(off, true); yield { op, key, val: b.subarray(off + 4, off + 4 + vl) }; off += 4 + vl; }
    else if (op === OP_DELRANGE) { const l = dv.getUint16(off, true); yield { op, key, hi: b.subarray(off + 2, off + 2 + l) }; off += 2 + l; }
    else if (op === OP_DEL) yield { op, key };
    else throw new Error('bad store operation ' + op);
  }
}
const u32be = (b, o) => ((b[o] << 24) | (b[o + 1] << 16) | (b[o + 2] << 8) | b[o + 3]) >>> 0;
const bkey = (sid, n) => { const k = new Uint8Array(9); k[0] = 66; new DataView(k.buffer).setUint32(1, sid); new DataView(k.buffer).setUint32(5, n); return k; };
const BLK = 65536;
// The load blob for the kernel: every record but the data blocks, as PUT operations.
function blobOf(entries) {
  let n = 0;
  for (const [k, v] of entries) n += 7 + k.length + v.length;
  const out = new Uint8Array(n), dv = new DataView(out.buffer);
  let o = 0;
  for (const [k, v] of entries) {
    out[o] = OP_PUT; dv.setUint16(o + 1, k.length, true); out.set(k, o + 3); o += 3 + k.length;
    dv.setUint32(o, v.length, true); out.set(v, o + 4); o += 4 + v.length;
  }
  return out;
}

// A system backup contains the values and keys normally written by the kernel.
// Check the record boundaries and directory graph before replacing persisted data.
// A record key or a name (at most 260 bytes) as a string, to look it up in a Set or a Map.
const keyOf = (b) => String.fromCharCode(...b);
function backupRecords(bytes) {
  const view = new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength);
  const records = [], seen = new Set(), anchors = [], names = new Map();
  const invalid = () => { throw new Error('Invalid system backup records.'); };
  const id = (data, offset) => {
    const n = u32be(data, offset);
    if (n > 4_000_000) invalid();
    return n;
  };
  const name = (data, offset) => {
    const part = data.subarray(offset);
    if (!part.length || part.length > 255 || part.includes(0) || part.includes(47)) invalid();
    if (part[0] === 46 && (part.length === 1 || (part.length === 2 && part[1] === 46))) invalid();
    return keyOf(part);
  };
  let format = false;
  for (let off = 0; off < bytes.length;) {
    if (bytes.length - off < 7 || bytes[off] !== OP_PUT) invalid();
    const keyLength = view.getUint16(off + 1, true);
    const valueOffset = off + 3 + keyLength;
    if (!keyLength || keyLength > 260 || valueOffset + 4 > bytes.length) invalid();
    const valueLength = view.getUint32(valueOffset, true);
    const end = valueOffset + 4 + valueLength;
    if (end > bytes.length) invalid();
    const key = bytes.subarray(off + 3, valueOffset);
    const val = bytes.subarray(valueOffset + 4, end);
    const raw = keyOf(key);
    if (seen.has(raw)) invalid();
    seen.add(raw);
    const type = String.fromCharCode(key[0]);
    if (type === 'I') {
      if (keyLength !== 1 || valueLength !== 8 || val[0] !== 85 || val[1] !== 67 ||
          val[2] !== 79 || val[3] !== 83 || view.getUint32(valueOffset + 8, true) !== SCHEMA) invalid();
      format = true;
    } else if (type === 'O') {
      if (keyLength !== 1 || valueLength !== 1 || val[0] !== 1) invalid();
    } else {
      if (keyLength < 5) invalid();
      const sid = id(key, 1);
      if (!sid) invalid();
      switch (type) {
        case 'A': {
          if (keyLength !== 5 || valueLength < 5) invalid();
          const parent = id(val, 0);
          if (!parent || parent >= sid) invalid();
          anchors.push([parent, name(val, 4), sid]);
          break;
        }
        case 'D': {
          if (valueLength !== 4) invalid();
          const child = id(val, 0);
          if (child === 1) invalid();
          names.set(sid + '/' + name(key, 5), [sid, child]);
          break;
        }
        case 'M': {
          if (keyLength !== 5 || valueLength < 44 || val[0] !== SCHEMA ||
              (val[1] !== 2 && val[1] !== 6 && val[1] !== 10)) invalid();
          if (val[1] === 10 ? valueLength > 44 + 4095 : valueLength !== 44) invalid();
          break;
        }
        case 'B':
          if (keyLength !== 9 || sid === 1 || !valueLength || valueLength > BLK ||
              u32be(key, 5) >= 65536) invalid();
          break;
        default: invalid();
      }
    }
    records.push({ key, val });
    off = end;
  }
  if (!format) invalid();
  for (const [parent, entry, child] of anchors) {
    const key = parent + '/' + entry;
    if (!names.has(key)) names.set(key, [parent, child]);
  }
  // Each persisted directory edge counts toward its child's indegree. A finite,
  // acyclic namespace can be walked from its roots without revisiting a parent.
  const children = new Map(), incoming = new Map();
  for (const [parent, child] of names.values()) {
    if (!child) continue;
    if (!children.has(parent)) children.set(parent, []);
    children.get(parent).push(child);
    incoming.set(child, (incoming.get(child) || 0) + 1);
    if (!incoming.has(parent)) incoming.set(parent, 0);
  }
  const queue = [...incoming].filter(([, count]) => !count).map(([sid]) => sid);
  for (let i = 0; i < queue.length; i++) {
    for (const child of children.get(queue[i]) || []) {
      const remaining = incoming.get(child) - 1;
      incoming.set(child, remaining);
      if (!remaining) queue.push(child);
    }
  }
  if (queue.length !== incoming.size) invalid();
  return records;
}

// ---- browser backend: IndexedDB ----
class IdbBackend {
  async open(name) {
    this.db = await new Promise((res, rej) => {
      const r = indexedDB.open(name, 1);
      r.onupgradeneeded = () => { r.result.createObjectStore('meta'); r.result.createObjectStore('blocks'); };
      r.onsuccess = () => res(r.result);
      r.onerror = () => rej(r.error);
    });
  }
  req(r) { return new Promise((res, rej) => { r.onsuccess = () => res(r.result); r.onerror = () => rej(r.error); }); }
  async load() {
    const tx = this.db.transaction('meta', 'readonly'), st = tx.objectStore('meta');
    const [keys, vals] = await Promise.all([this.req(st.getAllKeys()), this.req(st.getAll())]);
    return keys.map((k, i) => [new Uint8Array(k), new Uint8Array(vals[i])]);
  }
  snapshot(limit) {
    const tx = this.db.transaction(['meta', 'blocks'], 'readonly');
    const entries = [];
    let length = 0;
    let tooLarge = false;
    for (const name of ['meta', 'blocks']) {
      const cursor = tx.objectStore(name).openCursor();
      cursor.onsuccess = () => {
        const row = cursor.result;
        if (!row) return;
        length += 7 + row.key.byteLength + row.value.byteLength;
        if (length > limit) { tooLarge = true; tx.abort(); return; }
        entries.push([new Uint8Array(row.key), new Uint8Array(row.value)]);
        row.continue();
      };
    }
    return new Promise((resolve, reject) => {
      tx.oncomplete = () => resolve(blobOf(entries));
      tx.onabort = () => reject(tooLarge ? new Error('The saved system exceeds the backup size limit.') : tx.error);
    });
  }
  replace(entries) {
    return new Promise((resolve, reject) => {
      const tx = this.db.transaction(['meta', 'blocks'], 'readwrite', { durability: 'strict' });
      const meta = tx.objectStore('meta'), blocks = tx.objectStore('blocks');
      tx.oncomplete = resolve;
      tx.onabort = () => reject(tx.error || new Error('The browser could not restore the system.'));
      try {
        meta.clear();
        blocks.clear();
        for (const { key, val } of entries) {
          const objectStore = key[0] === 66 ? blocks : meta;
          objectStore.put(val.slice().buffer, key.slice().buffer);
        }
      } catch (error) {
        tx.abort();
        reject(error);
      }
    });
  }
  commit(batch, strict) {
    const tx = this.db.transaction(['meta', 'blocks'], 'readwrite', { durability: strict ? 'strict' : 'relaxed' });
    const meta = tx.objectStore('meta'), blocks = tx.objectStore('blocks');
    const buf = (u) => u.slice().buffer;
    for (const o of ops(batch, 12)) {
      const st = o.key[0] === 66 ? blocks : meta;
      if (o.op === OP_PUT) st.put(buf(o.val), buf(o.key));
      else if (o.op === OP_DEL) st.delete(buf(o.key));
      else st.delete(IDBKeyRange.bound(buf(o.key), buf(o.hi), false, true));
    }
    return new Promise((res, rej) => { tx.oncomplete = res; tx.onerror = tx.onabort = () => rej(tx.error || new Error('aborted')); });
  }
  async fetch(sid, size) {
    const st = this.db.transaction('blocks', 'readonly').objectStore('blocks');
    const vals = await this.req(st.getAll(IDBKeyRange.bound(bkey(sid, 0).buffer, bkey(sid + 1, 0).buffer, false, true)));
    return assemble(vals.map((v) => new Uint8Array(v)), size);
  }
  async put1(key, val) { const tx = this.db.transaction('meta', 'readwrite'); tx.objectStore('meta').put(val.slice().buffer, key.slice().buffer); await new Promise((r, j) => { tx.oncomplete = r; tx.onerror = () => j(tx.error); }); }
  async wipe() { const tx = this.db.transaction(['meta', 'blocks'], 'readwrite'); tx.objectStore('meta').clear(); tx.objectStore('blocks').clear(); await new Promise((r, j) => { tx.oncomplete = r; tx.onerror = () => j(tx.error); }); }
  async usage() { const e = navigator.storage && navigator.storage.estimate ? await navigator.storage.estimate() : {}; return { used: e.usage || 0, quota: e.quota || 0 }; }
  async persisted() { return navigator.storage && navigator.storage.persisted ? navigator.storage.persisted() : null; }
  async persist() { return navigator.storage && navigator.storage.persist ? navigator.storage.persist() : null; }
}
function assemble(parts, size) {
  const out = new Uint8Array(size);
  let o = 0;
  for (const p of parts) { if (o >= size) break; out.set(p.subarray(0, Math.min(p.length, size - o)), o); o += p.length; }
  if (o < size) throw new Error(`store holds ${o} of ${size} bytes`);
  return out;
}

// ---- Node backend: one append-only log file ----
// File: "UCOSLOG1", then transactions: 'T' u32 seq u32 length, the batch's operations, then
// 'C' u32 seq. A transaction without its commit record (a crash) is cut off at load.
// The index lives in memory: metadata values, and file offsets of data blocks.
class FileBackend {
  // quota (tests): behave like a browser that gives this origin `quota` bytes: usage is the
  // live data, and a batch whose new records do not fit is refused whole (nothing written)
  // reportQuota (tests): tell the kernel a larger quota than the one enforced, as a browser whose
  // estimate is off would: the kernel's own check passes and the batch itself is refused
  constructor(fs, path, crashAfter, quota, reportQuota) { this.fs = fs; this.path = path; this.crashAfter = crashAfter || 0; this.writes = 0; this.quota = quota || 0; this.reportQuota = reportQuota || 0; }
  write(fd, buf, pos) {
    if (this.crashAfter && ++this.writes >= this.crashAfter) { // test mode: die in the middle of this write
      this.fs.writeSync(fd, buf, 0, buf.length >> 1, pos);
      process.stdout.write(`\n[store] crash test: stopped at storage write ${this.writes}\n`);
      process.exit(137);
    }
    this.fs.writeSync(fd, buf, 0, buf.length, pos);
  }
  async open() {
    const fs = this.fs;
    if (!fs.existsSync(this.path)) fs.writeFileSync(this.path, 'UCOSLOG1');
    this.fd = fs.openSync(this.path, 'r+');
    this.meta = new Map(); this.blocks = new Map(); // key (latin1) -> value; sid -> Map(block -> [off, len])
    const size = fs.fstatSync(this.fd).size;
    // a buffered reader: metadata is read, block data only skipped (its offset is kept)
    let bufOff = 0, buf = Buffer.alloc(0);
    const at = (off, len) => {
      if (off < bufOff || off + len > bufOff + buf.length) { bufOff = off; buf = Buffer.alloc(Math.max(len, 1 << 14)); /* small: block data is skipped, not read */ buf = buf.subarray(0, fs.readSync(this.fd, buf, 0, buf.length, off)); }
      return buf.subarray(off - bufOff, off - bufOff + len);
    };
    if (size < 8 || at(0, 8).toString('latin1') !== 'UCOSLOG1') throw new Error('not a UC.OS store file');
    let off = 8, good = 8;
    while (off + 9 <= size) {
      const h = at(off, 9);
      if (h[0] !== 84 /* T */) break;
      const len = h.readUInt32LE(5), end = off + 9 + len;
      if (end + 5 > size || at(end, 1)[0] !== 67 /* C */) break; // a torn last transaction
      const ops = [];
      for (let q = off + 9; q < end;) {
        const oh = at(q, 3), op = oh[0], kl = oh.readUInt16LE(1), key = Uint8Array.from(at(q + 3, kl));
        q += 3 + kl;
        if (op === OP_PUT) { const vl = at(q, 4).readUInt32LE(0); ops.push({ op, key, off: q + 4, len: vl, val: key[0] === 66 ? null : Uint8Array.from(at(q + 4, vl)) }); q += 4 + vl; }
        else if (op === OP_DELRANGE) { const l = at(q, 2).readUInt16LE(0); ops.push({ op, key, hi: Uint8Array.from(at(q + 2, l)) }); q += 2 + l; }
        else if (op === OP_DEL) ops.push({ op, key });
        else throw new Error('bad store operation ' + op);
      }
      this.index(ops);
      off = good = end + 5;
    }
    if (good < size) fs.ftruncateSync(this.fd, good);
    this.size = good;
  }
  // apply parsed operations to the index
  index(list) {
    for (const o of list) {
      const kind = o.key[0];
      if (kind === 66) {
        const sid = u32be(o.key, 1), n = u32be(o.key, 5);
        if (o.op === OP_PUT) { let m = this.blocks.get(sid); if (!m) this.blocks.set(sid, (m = new Map())); m.set(n, [o.off, o.len]); }
        else if (o.op === OP_DEL) this.blocks.get(sid)?.delete(n);
        else { const hs = u32be(o.hi, 1), m = this.blocks.get(sid); if (m) { for (const k of m.keys()) if (k >= n) m.delete(k); if (!m.size || hs > sid + 1) this.blocks.delete(sid); } }
      } else {
        const k = Buffer.from(o.key).toString('latin1');
        if (o.op === OP_PUT) this.meta.set(k, o.val);
        else if (o.op === OP_DEL) this.meta.delete(k);
        else { const hi = Buffer.from(o.hi).toString('latin1'); for (const x of [...this.meta.keys()]) if (x >= k && x < hi) this.meta.delete(x); }
      }
    }
  }
  async load() { return [...this.meta].map(([k, v]) => [Buffer.from(k, 'latin1'), v]); }
  async commit(batch) {
    const body = batch.subarray(12), head = Buffer.alloc(9), tail = Buffer.alloc(5);
    if (this.quota) { // the check a browser makes: the batch's writes must fit in what is left
      let add = 0;
      for (const o of ops(body)) if (o.op === OP_PUT) add += o.key.length + o.val.length + 16;
      if (add && this.live() + add > this.quota) { const e = new Error(`no room: ${this.live() + add} bytes would exceed the quota of ${this.quota}`); e.name = 'QuotaExceededError'; throw e; }
    }
    head[0] = 84;
    const seq = new DataView(batch.buffer, batch.byteOffset).getUint32(4, true);
    head.writeUInt32LE(seq, 1); head.writeUInt32LE(body.length, 5);
    tail[0] = 67; tail.writeUInt32LE(seq, 1);
    const start = this.size;
    this.write(this.fd, head, start);
    // the operations go out one by one, so that a crash test can stop between any two
    let o = 0;
    for (const op of ops(body)) {
      const end = op.op === OP_PUT ? op.val.byteOffset + op.val.length - body.byteOffset : op.op === OP_DELRANGE ? op.hi.byteOffset + op.hi.length - body.byteOffset : op.key.byteOffset + op.key.length - body.byteOffset;
      this.write(this.fd, body.subarray(o, end), start + 9 + o);
      o = end;
    }
    this.write(this.fd, tail, start + 9 + body.length);
    this.fs.fsyncSync(this.fd);
    this.size = start + 9 + body.length + 5;
    this.index([...ops(body)].map((o) => ({ ...o, off: o.val ? start + 9 + (o.val.byteOffset - body.byteOffset) : 0, len: o.val ? o.val.length : 0, val: o.val && o.key[0] !== 66 ? Uint8Array.from(o.val) : null })));
    if (this.size > 64 << 20 && this.size > 2 * this.live()) await this.compact();
  }
  live() { let n = 0; for (const [k, v] of this.meta) n += k.length + v.length + 7; for (const m of this.blocks.values()) for (const [, l] of m.values()) n += l + 16; return n; }
  readAt(off, len) { const b = Buffer.alloc(len); this.fs.readSync(this.fd, b, 0, len, off); return b; }
  async fetch(sid, size) {
    const m = this.blocks.get(sid), parts = [];
    for (let n = 0; n * BLK < size; n++) { const e = m && m.get(n); if (!e) throw new Error(`block ${n} of ${sid} missing`); parts.push(this.readAt(e[0], e[1])); }
    return assemble(parts, size);
  }
  // Rewrite the live records into a new file, then rename it over the old one (atomic).
  compact() {
    const fs = this.fs, tmp = this.path + '.new';
    const entries = [...this.meta].map(([k, v]) => [Buffer.from(k, 'latin1'), v]);
    for (const [sid, m] of this.blocks) for (const [n, [off, len]] of m) entries.push([bkey(sid, n), this.readAt(off, len)]);
    const body = blobOf(entries), head = Buffer.alloc(9), tail = Buffer.alloc(5);
    head[0] = 84; head.writeUInt32LE(0, 1); head.writeUInt32LE(body.length, 5); tail[0] = 67;
    const fd = fs.openSync(tmp, 'w');
    this.write(fd, Buffer.from('UCOSLOG1'), 0); this.write(fd, head, 8); this.write(fd, body, 17); this.write(fd, tail, 17 + body.length);
    fs.fsyncSync(fd); fs.closeSync(fd);
    fs.renameSync(tmp, this.path);
    fs.closeSync(this.fd);
    return this.open();
  }
  async put1(key, val) { const b = blobOf([[key, val]]), h = new Uint8Array(12 + b.length); h.set(b, 12); new DataView(h.buffer).setUint32(4, 0, true); await this.commit(Buffer.from(h.buffer)); }
  async wipe() { this.fs.ftruncateSync(this.fd, 8); this.size = 8; this.meta.clear(); this.blocks.clear(); }
  async usage() {
    if (this.quota) return { used: this.live(), quota: this.reportQuota || this.quota };
    let quota = 0;
    try { const s = this.fs.statfsSync(this.path); quota = this.size + s.bavail * s.bsize; } catch {}
    return { used: this.size, quota };
  }
  async persisted() { return true; } // a file on disk is not evicted
  async persist() { return true; }
}
const isQuota = (e) => !!e && (e.name === 'QuotaExceededError' || e.code === 'ENOSPC' || e.code === 'EDQUOT' || (e.inner && e.inner.name === 'QuotaExceededError'));

// openStore({ kind: 'idb' | 'file', name, path, fs, crashAfter, readOnly, log }) -> store or null.
// Call before boot(); pass the result to boot({ store }).
export async function openStore(o) {
  const log = o.log || (() => {});
  const be = o.kind === 'file' ? new FileBackend(o.fs, o.path, o.crashAfter, o.quota, o.reportQuota) : new IdbBackend();
  await be.open(o.name || 'ucos-store');
  let entries = await be.load();
  const info = entries.find(([k]) => k.length === 1 && k[0] === 73 /* I */);
  if (info && new DataView(info[1].buffer, info[1].byteOffset).getUint32(4, true) !== SCHEMA) {
    log(`[store] the stored files use format ${new DataView(info[1].buffer, info[1].byteOffset).getUint32(4, true)}, this build reads ${SCHEMA}: booting without them, the store is left untouched\n`);
    return null;
  }
  if (!info && !o.readOnly) {
    const v = new Uint8Array(8); v.set([85, 67, 79, 83]); new DataView(v.buffer).setUint32(4, SCHEMA, true);
    await be.put1(new Uint8Array([73]), v);
  }
  // Record 'O': this store was written by a system with users and permissions. A store
  // without it (written before) gets its image files' owners from the image at the next boot
  // (kernel flag 8, store.c apply_meta); the record is added once that boot has started.
  const OWNERS = new Uint8Array([79]);
  const owners = entries.some(([k]) => k.length === 1 && k[0] === 79);
  if (!info && !owners && !o.readOnly) await be.put1(OWNERS, new Uint8Array([1]));
  const migrate = !!info && !owners;
  entries = entries.filter(([k]) => !(k.length === 1 && (k[0] === 73 || k[0] === 79)));
  const blob = blobOf(entries);
  let k = null, mem = null, busy = false, timer = 0, urgent = false, stopped = false, replacing = false;
  const stats = { batches: 0, bytes: 0, ms: 0, fetches: 0, fetchMs: 0 };
  // The kernel learns the browser's figures (statfs, /proc/ucos-store, the 80% and 95%
  // warnings) from these pushes: after every drain, at boot, and every 5 minutes while the
  // page is visible (the quota can change on its own). Nothing runs on the system call path.
  let lastUsed = -1, lastQuota = -1;
  async function usage() {
    try {
      const u = await be.usage();
      if (u.used !== lastUsed || u.quota !== lastQuota) { lastUsed = u.used; lastQuota = u.quota; k.store_usage(u.used, u.quota); }
    } catch {}
  }
  // Ask the browser to keep the data (navigator.storage.persist) once, after the first batch
  // that stored something: by then the user has made changes worth keeping. Chrome and Safari
  // answer silently from how the site is used; Firefox shows a prompt, which then comes as a
  // consequence of saving, not at first sight of the page.
  let askedPersist = false;
  async function persistence(ask) {
    try {
      let p = await be.persisted();
      if (!p && ask && !askedPersist) { askedPersist = true; p = await be.persist(); log(`[store] the browser ${p ? 'will keep' : 'may evict'} the stored files (persist() ${p ? 'granted' : 'not granted'})\n`); }
      if (p !== null && p !== undefined) k.store_persisted(p ? 1 : 0);
    } catch {}
  }
  let fullLogged = false;
  async function drain() {
    timer = 0;
    if (busy || stopped || replacing || !k) return;
    busy = true;
    try {
      while (!replacing && k.store_pending()) {
        const strict = urgent; urgent = false;
        const len = k.store_drain(0), ptr = k.store_batch();
        const batch = mem().slice(ptr, ptr + len), seq = new DataView(batch.buffer).getUint32(4, true);
        const t0 = performance.now();
        let ok = 1;
        try { await be.commit(o.kind === 'file' ? Buffer.from(batch.buffer) : batch, strict); }
        catch (e) {
          ok = isQuota(e) ? 2 : 0; // 2: no room; the kernel keeps the changes and answers ENOSPC
          if (ok === 0 || !fullLogged) log(`[store] writing a batch failed: ${e && e.message}\n`);
          if (ok === 2) fullLogged = true;
        }
        stats.batches++; stats.bytes += len; stats.ms += performance.now() - t0;
        k.store_done(seq, ok);
        if (ok === 1) { fullLogged = false; if (!askedPersist) persistence(true); }
        if (ok === 0) { stopped = true; break; }
        if (ok === 2) break;
      }
      await usage();
    } finally { busy = false; }
    if (k.store_pending() && !stopped) schedule(urgent);
  }
  function schedule(now) {
    if (now) urgent = true;
    if (busy || stopped || replacing) return;
    if (now) { clearTimeout(timer); timer = 0; Promise.resolve().then(drain); }
    else if (!timer) timer = setTimeout(drain, DELAY_MS);
  }
  async function savePending() {
    const target = k.store_change();
    schedule(true);
    for (let attempt = 0; attempt < 400; attempt++) {
      const saved = k.store_saved(target);
      if (saved > 0) return;
      if (saved < 0 || stopped) break;
      await new Promise(resolve => setTimeout(resolve, 25));
    }
    throw new Error('Browser storage could not confirm the save. Keep this tab open and check available storage.');
  }
  return {
    blob, stats, records: entries.length,
    // host imports the kernel calls; none of them calls back into the kernel directly
    imports: {
      store_kick: (u) => schedule(!!u),
      store_fetch: (sid, size) => {
        const t0 = performance.now();
        be.fetch(sid, size).then((data) => {
          const p = k.store_fill_ptr(sid, size);
          if (p || !size) { if (size) mem().set(data, p); k.store_filled(sid, 1); }
          else k.store_filled(sid, 0);
          stats.fetches++; stats.fetchMs += performance.now() - t0;
        }, (e) => { log(`[store] reading inode ${sid}: ${e && e.message}\n`); k.store_filled(sid, 0); });
      },
      store_wipe: () => { if (replacing || stopped) return; stopped = true; clearTimeout(timer); be.wipe().catch((e) => log(`[store] wipe: ${e && e.message}\n`)); },
    },
    // before kmain: hand the stored records to the kernel
    preboot(kernel, put, flags) {
      k = kernel; mem = () => new Uint8Array(k.memory.buffer);
      if (k.store_schema() !== SCHEMA) throw new Error('kernel and boot/store.mjs disagree on the store format');
      k.store_boot(blob.length ? put(blob) : 0, blob.length, (o.readOnly ? 2 : 1) | (flags || 0) | (migrate ? 8 : 0));
    },
    started() {
      if (migrate && !o.readOnly) be.put1(OWNERS, new Uint8Array([1])).catch((e) => log(`[store] marking the store: ${e && e.message}\n`));
      usage(); persistence(false);
      if (typeof document !== 'undefined') { const t = setInterval(() => { if (!document.hidden && !stopped) usage(); }, 300000); if (t.unref) t.unref(); }
    },
    flush() { schedule(true); return new Promise((res) => { const t = () => (busy || (k && k.store_pending() && !stopped) ? setTimeout(t, 5) : res()); t(); }); },
    readFile: (sid, size) => be.fetch(sid, size),
    saveSettings: savePending,
    async snapshot(limit) {
      await savePending();
      return be.snapshot(limit);
    },
    async restore(snapshot) {
      const entries = backupRecords(snapshot);
      replacing = true;
      clearTimeout(timer);
      timer = 0;
      try {
        while (busy) await new Promise(resolve => setTimeout(resolve, 5));
        await be.replace(entries);
        stopped = true;
      } finally {
        replacing = false;
        if (!stopped) schedule(true);
      }
    },
    wipe: () => be.wipe(),
  };
}

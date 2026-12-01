// SPDX-License-Identifier: GPL-2.0-or-later
// v1 stores only the desktop's built-in settings slots, in kernel/vfs.c order.
const FILES = ['theme', 'window manager', 'bar', 'launcher', 'terminal', 'fetch'];
const FILE_LIMIT = 64 * 1024;
const ARCHIVE_LIMIT = 1024 * 1024;
const encode = new TextEncoder();
const decode = new TextDecoder('utf-8', { fatal: true });
const MAGIC = encode.encode('UCOSSET1');
const SYSTEM_MAGIC = encode.encode('UCOSSYS1');
const SYSTEM_LIMIT = 256 * 1024 * 1024;
const BUILD_ID_SIZE = 64; // SHA-256 of the kernel followed by SHA-256 of the initrd
const SALT_SIZE = 16, IV_SIZE = 12, TAG_SIZE = 16;
const HEADER_SIZE = MAGIC.length + SALT_SIZE + IV_SIZE;

// Base64 of a small file. Browsers before the Uint8Array methods (Chrome and Edge before
// 140) get the same result from btoa and atob.
function toBase64(bytes) {
  if (bytes.toBase64) return bytes.toBase64();
  let text = '';
  for (let i = 0; i < bytes.length; i += 0x8000) text += String.fromCharCode(...bytes.subarray(i, i + 0x8000));
  return btoa(text);
}
function fromBase64(text) {
  if (Uint8Array.fromBase64) return Uint8Array.fromBase64(text, { lastChunkHandling: 'strict' });
  if (text.length % 4 || !/^[A-Za-z0-9+/]*={0,2}$/.test(text)) throw new Error();
  return Uint8Array.from(atob(text), (c) => c.charCodeAt(0));
}

async function deriveKey(password, salt) {
  const material = await crypto.subtle.importKey('raw', encode.encode(password), 'PBKDF2', false, ['deriveKey']);
  return crypto.subtle.deriveKey(
    { name: 'PBKDF2', salt, iterations: 600000, hash: 'SHA-256' },
    material, { name: 'AES-GCM', length: 256 }, false, ['encrypt', 'decrypt'],
  );
}

async function sealArchive(magic, plaintext, password) {
  const header = new Uint8Array(HEADER_SIZE);
  header.set(magic);
  crypto.getRandomValues(header.subarray(MAGIC.length));
  const salt = header.subarray(MAGIC.length, MAGIC.length + SALT_SIZE);
  const iv = header.subarray(MAGIC.length + SALT_SIZE);
  const key = await deriveKey(password, salt);
  const ciphertext = await crypto.subtle.encrypt({ name: 'AES-GCM', iv, additionalData: header }, key, plaintext);
  return new Blob([header, ciphertext], { type: 'application/octet-stream' });
}

async function decryptArchive(archive, password, magic, limit) {
  if (archive.size < HEADER_SIZE + TAG_SIZE || archive.size > limit) {
    throw new Error('Backup size is outside the supported range.');
  }
  const bytes = new Uint8Array(await archive.arrayBuffer());
  if (!magic.every((byte, index) => byte === bytes[index])) {
    throw new Error('Unsupported backup format.');
  }
  const header = bytes.subarray(0, HEADER_SIZE);
  const salt = header.subarray(MAGIC.length, MAGIC.length + SALT_SIZE);
  const iv = header.subarray(MAGIC.length + SALT_SIZE);
  const key = await deriveKey(password, salt);
  try {
    return new Uint8Array(await crypto.subtle.decrypt(
      { name: 'AES-GCM', iv, additionalData: header }, key, bytes.subarray(HEADER_SIZE),
    ));
  } catch {
    throw new Error('Incorrect password or damaged backup.');
  }
}

export function sealSettings(files, password) {
  const plaintext = encode.encode(JSON.stringify(files.map(file => file ? toBase64(file) : null)));
  return sealArchive(MAGIC, plaintext, password);
}

export async function openSettings(archive, password) {
  const plaintext = await decryptArchive(archive, password, MAGIC, ARCHIVE_LIMIT);
  try {
    const files = JSON.parse(decode.decode(plaintext));
    if (!Array.isArray(files) || files.length !== FILES.length || files.every(file => file === null)) throw new Error();
    return files.map(file => {
      if (file === null) return null;
      if (typeof file !== 'string' || file.length > Math.ceil(FILE_LIMIT / 3) * 4) throw new Error();
      const data = fromBase64(file);
      if (data.length > FILE_LIMIT) throw new Error();
      return data;
    });
  } catch {
    throw new Error('Invalid settings backup contents.');
  }
}

// SHA-256 of a large array, off the page's thread. The array is given away: it is empty
// here afterwards. It is given only once the worker has said that it runs, so where a
// worker cannot be made or started the bytes are still here and the hash is done here.
function hashAway(data) {
  return new Promise((resolve, reject) => {
    let worker, url, given = false;
    const here = () => { crypto.subtle.digest('SHA-256', data).then(resolve, reject); };
    try {
      url = URL.createObjectURL(new Blob(['onmessage = async (e) => { postMessage(await crypto.subtle.digest("SHA-256", e.data)); close(); }; postMessage(0);'], { type: 'text/javascript' }));
      worker = new Worker(url);
    } catch { if (url) URL.revokeObjectURL(url); here(); return; }
    const end = () => { worker.terminate(); URL.revokeObjectURL(url); };
    worker.onmessage = (e) => {
      if (e.data instanceof ArrayBuffer) { end(); resolve(e.data); return; }
      given = true;
      const whole = data.byteOffset === 0 && data.byteLength === data.buffer.byteLength;
      if (whole) worker.postMessage(data.buffer, [data.buffer]);
      else worker.postMessage(data.slice().buffer);
    };
    worker.onerror = () => { end(); if (given) reject(new Error('Could not compute the build identity.')); else here(); };
  });
}

async function sealSystem(store, password, identity) {
  const snapshot = await store.snapshot(SYSTEM_LIMIT);
  const payload = new Uint8Array(BUILD_ID_SIZE + snapshot.length);
  payload.set(await identity());
  payload.set(snapshot, BUILD_ID_SIZE);
  return sealArchive(SYSTEM_MAGIC, payload, password);
}

async function openSystem(archive, password, identity) {
  const payload = await decryptArchive(archive, password, SYSTEM_MAGIC,
    SYSTEM_LIMIT + BUILD_ID_SIZE + HEADER_SIZE + TAG_SIZE);
  const id = await identity();
  if (!id.every((byte, i) => byte === payload[i])) {
    throw new Error('This backup requires the same UC.OS build it was exported from.');
  }
  return payload.subarray(BUILD_ID_SIZE);
}

async function readSettings(sys, store) {
  const k = sys.k;
  const files = FILES.map((name, slot) => {
    const result = k.settings_read(slot);
    if (result === -2) return null; // ENOENT
    if (result) throw new Error('Could not read ' + name + ' settings (' + -result + ').');
    const [size, ptr, sid] = new Uint32Array(k.memory.buffer, k.settings_read_info(), 3);
    return sid && size
      ? store.readFile(sid, size)
      : new Uint8Array(k.memory.buffer, size ? ptr : 0, size).slice();
  });
  const snapshot = await Promise.all(files);
  if (snapshot.every(file => file === null)) throw new Error('No supported settings files were found.');
  return snapshot;
}

export function settingsDialog(sys, store, canvas, kernel, initrd) {
  const dialog = document.getElementById('settings-backup');
  const form = dialog.querySelector('form');
  const password = form.elements['password'];
  const file = form.elements['backup'];
  const status = dialog.querySelector('output');
  const exportButton = form.querySelector('button[value=export]');
  const importButton = form.querySelector('button[value=import]');
  const closeButton = form.elements['close'];
  const canEncrypt = !!globalThis.crypto?.subtle;
  const systemButton = form.querySelector('button[value=system]');
  // The build identity is hashed once, a second after the start, and not at the first
  // backup: a closure that kept the image for later would hold all of it (about 13 MB) for
  // as long as the page lives. The image goes to a worker that ends after the one hash,
  // because the hash of that many bytes stops the page for several frames when it is asked
  // for here; and not at the start, where even starting the worker delays the first frame.
  // The kernel has its own copy by now, so nothing else reads these bytes.
  let image = [kernel, initrd], buildId = null;
  const identity = () => {
    if (buildId) return buildId;
    const [k, i] = image;
    image = null;
    buildId = Promise.all([crypto.subtle.digest('SHA-256', k), hashAway(i)]).then((digests) => {
      const id = new Uint8Array(BUILD_ID_SIZE);
      digests.forEach((digest, slot) => id.set(new Uint8Array(digest), slot * 32));
      return id;
    });
    buildId.catch(() => {});
    return buildId;
  };
  if (canEncrypt) setTimeout(identity, 1000);
  else image = null;

  function updateControls() {
    exportButton.disabled = busy || !canEncrypt;
    systemButton.disabled = busy || !canEncrypt || !store;
    importButton.disabled = busy || !canEncrypt || !store;
    closeButton.disabled = busy;
    password.disabled = busy || !canEncrypt;
    file.disabled = busy || !canEncrypt || !store;
  }
  let busy = false;

  dialog.addEventListener('cancel', event => { if (busy) event.preventDefault(); });
  dialog.addEventListener('close', () => { form.reset(); canvas.focus(); });
  closeButton.addEventListener('click', () => dialog.close());
  form.addEventListener('submit', async event => {
    event.preventDefault();
    if (busy || !canEncrypt) return;
    const action = event.submitter?.value;
    if (!action) return;
    const importing = action === 'import';
    const exportingSystem = action === 'system';
    if ((importing || exportingSystem) && !store) return;
    const backup = file.files[0];
    const secret = password.value;
    if (importing && !backup) { status.textContent = 'Choose a backup file to import.'; return; }
    if (!importing && secret.length < 12) { status.textContent = 'Use a password of at least 12 characters.'; return; }

    busy = true;
    updateControls();
    status.textContent = importing ? 'Opening backup…' : 'Creating backup…';
    try {
      if (importing) {
        const magic = new Uint8Array(await backup.slice(0, MAGIC.length).arrayBuffer());
        if (SYSTEM_MAGIC.every((byte, i) => byte === magic[i])) {
          const snapshot = await openSystem(backup, secret, identity);
          if (!confirm('Replace all saved UC.OS files, apps and settings in this browser profile? UC.OS will restart.')) {
            status.textContent = 'Import canceled.';
            return;
          }
          status.textContent = 'Restoring saved system…';
          await store.restore(snapshot);
          location.reload();
          return;
        }
        const files = await openSettings(backup, secret);
        const names = FILES.filter((_, slot) => files[slot] !== null);
        if (!confirm('Replace these settings and restart UC.OS?\n\n' + names.join(', '))) {
          status.textContent = 'Import canceled.';
          return;
        }
        await store.saveSettings();
        let mask = 0, sizes;
        try {
          sizes = files.map((data, slot) => {
            if (data === null) return 0;
            mask |= 1 << slot;
            // The kernel lends a buffer for the slot. Ask first and look at the memory after:
            // the request may grow the kernel's memory, which replaces sys.memory.buffer.
            const buffer = sys.k.settings_write_buffer(slot);
            if (!buffer) throw new Error('Not enough memory to replace the settings files.');
            new Uint8Array(sys.memory.buffer, buffer, data.length).set(data);
            return data.length;
          });
        } catch (error) {
          // Buffers already lent hold decrypted settings. An empty request writes nothing,
          // and the kernel clears and frees them as after any other request.
          sys.k.settings_write(0, 0, 0, 0, 0, 0, 0);
          throw error;
        }
        // settings_write clears the buffers and gives them back, whatever the result
        const result = sys.k.settings_write(mask, ...sizes);
        if (result) throw new Error('Could not replace the settings files (' + -result + '). Check that the configuration paths are regular files.');
        await store.saveSettings();
        location.reload();
      } else {
        const archive = exportingSystem
          ? await sealSystem(store, secret, identity)
          : await sealSettings(await readSettings(sys, store), secret);
        const url = URL.createObjectURL(archive);
        const link = document.createElement('a');
        link.href = url;
        link.download = exportingSystem ? 'ucos-system.ucosbak' : 'ucos-settings.ucosbak';
        link.click();
        setTimeout(() => URL.revokeObjectURL(url), 30000);
        status.textContent = exportingSystem ? 'System backup downloaded.' : 'Settings backup downloaded.';
      }
    } catch (error) {
      status.textContent = error.message;
    } finally {
      password.value = '';
      busy = false;
      updateControls();
    }
  });
  return () => {
    status.textContent = '';
    if (!canEncrypt) {
      status.textContent = 'Open UC.OS on localhost or over HTTPS to use encrypted backups.';
    } else if (!store) {
      status.textContent = 'Settings export is available. System backup and import require browser storage and a session opened without ?nostore.';
    }
    updateControls();
    dialog.showModal();
  };
}

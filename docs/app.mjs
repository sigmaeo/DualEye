import { WorkshopLink } from './ble.mjs';
import {
  ASSETS, MAX_PROFILE, assetReference, exportProject, importProject, makeTemplate, normalizeSound,
  profilePacket, readBMP, readyProfile, resolveFile, setAsset, setSound, soundSettings,
} from './profile.mjs';
import { renderEyes } from './preview.mjs';
import { strings } from './strings.mjs';

const byId = id => document.getElementById(id);
let language = navigator.language.startsWith('en') ? 'en' : 'de';
try {
  const savedLanguage = localStorage.getItem('workshop-language');
  if (Object.hasOwn(strings, savedLanguage)) language = savedLanguage;
} catch { /* The system language still works with browser storage disabled. */ }
const t = key => strings[language][key];
let statusKey = '';
let statusError = false;
let deviceKey = '';
let storageKey = 'storageHint';
let project;
let template;
let profile;
let fileBusy = true;
let connecting = false;
let upload;
let chosenAsset;
let gaze = 0;
let imageURLs = [];
let audioURL;
let database;
const eyeSides = ['left', 'right'];
const link = new WorkshopLink(() => {
  updateConnection();
  if (!upload) show('disconnected');
});

function show(key, error = false) {
  statusKey = key;
  statusError = error;
  const message = byId('message');
  const text = key ? t(key) : '';
  if (message.textContent !== text) message.textContent = text;
  message.dataset.error = String(error);
}

function showError(error) {
  show(t(error.message) ? error.message : 'fileRead', true);
}

function statusDevice(key) {
  deviceKey = key;
  byId('device-message').textContent = key ? t(key) : '';
}

function statusStorage(key) {
  storageKey = key;
  byId('storage-status').textContent = t(key);
}

function openDatabase() {
  return database ??= new Promise((resolve, reject) => {
    const request = indexedDB.open('creature-workshop', 1);
    request.onupgradeneeded = () => request.result.createObjectStore('workshop');
    request.onsuccess = () => resolve(request.result);
    request.onerror = () => reject(request.error);
  });
}

async function restoreProject() {
  const db = await openDatabase();
  return new Promise((resolve, reject) => {
    const request = db.transaction('workshop').objectStore('workshop').get('current');
    request.onsuccess = () => resolve(request.result);
    request.onerror = () => reject(request.error);
  });
}

async function saveProject() {
  const db = await openDatabase();
  return new Promise((resolve, reject) => {
    const transaction = db.transaction('workshop', 'readwrite');
    transaction.objectStore('workshop').put(project, 'current');
    transaction.oncomplete = resolve;
    transaction.onabort = () => reject(transaction.error);
  });
}

function download(blob, name) {
  const url = URL.createObjectURL(blob);
  const anchor = Object.assign(document.createElement('a'), { href: url, download: name });
  document.body.append(anchor);
  anchor.click();
  anchor.remove();
  setTimeout(() => URL.revokeObjectURL(url), 30000);
}

function button(key, action, style = 'secondary') {
  const element = document.createElement('button');
  element.type = 'button';
  element.className = `button small ${style}`;
  element.textContent = t(key);
  element.addEventListener('click', action);
  return element;
}

function renderAssets() {
  for (const url of imageURLs) URL.revokeObjectURL(url);
  imageURLs = [];
  byId('shared-assets').replaceChildren();
  byId('eye-assets').replaceChildren();
  for (const asset of ASSETS) {
    const card = document.createElement('article');
    card.className = 'asset-card';
    const file = project && resolveFile(project, assetReference(project, asset));
    if (file) {
      const url = URL.createObjectURL(new Blob([file.bytes], { type: 'image/bmp' }));
      imageURLs.push(url);
      const image = Object.assign(document.createElement('img'), { className: 'asset-image', src: url, alt: '' });
      card.append(image);
    }
    const title = document.createElement('h2');
    title.textContent = t(asset.label);
    const details = document.createElement('p');
    details.className = 'description';
    if (file) {
      const { width, height } = readBMP(file.bytes, asset.lid);
      details.textContent = `${file.name.split('/').at(-1)} · ${width} × ${height} px`;
    } else {
      const colorKey = asset.key.replace('Texture', 'Color');
      details.textContent = t(asset.lid ? 'noLid' :
        asset.eye && !project?.config[asset.eye]?.[colorKey] ? 'useShared' : 'solidColor');
    }
    const actions = document.createElement('div');
    actions.className = 'file-actions';
    const replace = button('replace', () => {
      chosenAsset = asset;
      byId('bitmap-file').click();
    });
    replace.dataset.edit = '';
    actions.append(replace, button('template', () => {
      const bytes = template?.files.get(`hazel/${asset.sample}`);
      if (bytes) download(new Blob([bytes], { type: 'image/bmp' }), asset.sample);
      else show('templateUnavailable', true);
    }, 'quiet'));
    if (file) {
      const remove = button('remove', () => {
        setAsset(project, asset, null);
        changed();
      }, 'quiet');
      remove.dataset.edit = '';
      actions.append(remove);
    }
    card.append(title, details, actions);
    byId(asset.eye ? 'eye-assets' : 'shared-assets').append(card);
  }
}

function draw() {
  if (profile) renderEyes([byId('eye-left'), byId('eye-right')], profile, gaze);
}

function renderSound() {
  const player = byId('sound-player');
  if (audioURL) {
    URL.revokeObjectURL(audioURL);
    player.removeAttribute('src');
    player.load();
    audioURL = undefined;
  }
  const settings = soundSettings(project.config);
  const file = resolveFile(project, settings.file);
  byId('sound-name').textContent = file ?
    `${file.name.split('/').at(-1)} · ${new Intl.NumberFormat(language, { maximumFractionDigits: 2 }).format(profile.pcm.length / 32000)} s` : t('deviceSound');
  byId('sound-name').removeAttribute('data-text');
  byId('remove-sound').hidden = !file;
  player.hidden = !file;
  if (file) {
    audioURL = URL.createObjectURL(new Blob([file.bytes], { type: 'audio/wav' }));
    player.src = audioURL;
    player.volume = settings.volume / 100;
  }
}

const toHex = rgb => '#' + rgb.map(value => value.toString(16).padStart(2, '0')).join('');
const fromHex = hex => [1, 3, 5].map(offset => Number.parseInt(hex.slice(offset, offset + 2), 16));

function renderForm() {
  const config = project.config;
  byId('eye-radius').value = profile.radius;
  byId('iris-radius').value = profile.irisRadius;
  byId('iris-radius').max = profile.radius - 1;
  byId('pupil-color').value = toHex(config.pupilColor ?? [0, 0, 0]);
  byId('back-color').value = toHex(config.backColor ?? [140, 40, 20]);
  eyeSides.forEach((side, index) => {
    byId(`${side}-pupil`).value = toHex(profile.colors[index * 2]);
    byId(`${side}-background`).value = toHex(profile.colors[index * 2 + 1]);
  });
  byId('sound-enabled').checked = profile.audio.enabled;
  byId('sound-volume').value = profile.audio.volume;
  byId('sound-volume-value').value = `${profile.audio.volume} %`;
  byId('sound-pause').value = profile.audio.pause;
  const ignored = ['boopThreshold', 'eyelidIndex'];
  const supported = new Set([...ASSETS.map(asset => asset.key), 'eyeRadius', 'irisRadius', 'left', 'right',
    'irisColor', 'scleraColor', 'pupilColor', 'backColor', 'workshopSound', ...ignored]);
  const overrides = new Set(['irisTexture', 'scleraTexture', 'irisColor', 'scleraColor', 'pupilColor', 'backColor']);
  const notice = byId('config-notice');
  notice.hidden = !Object.keys(config).some(key => !supported.has(key)) &&
    !['left', 'right'].some(eye => Object.keys(config[eye] ?? {}).some(key => !overrides.has(key))) &&
    (!config.eyelidIndex || config.eyelidIndex === '0x00');
  notice.textContent = t('configNotice');
}

function updateConnection() {
  byId('connection-label').textContent = t(link.connected ? 'connected' : 'connect');
  byId('connection').dataset.online = String(link.connected);
  byId('choose-device').hidden = link.connected;
  byId('disconnect').hidden = !link.connected;
  byId('choose-device').disabled = connecting;
  byId('disconnect').disabled = !!upload;
}

function updateControls() {
  const busy = fileBusy || !!upload;
  byId('upload').disabled = !profile || busy || connecting;
  byId('save-zip').disabled = !profile || busy;
  byId('open-zip').disabled = busy;
  for (const id of ['eye-radius', 'iris-radius', 'pupil-color', 'back-color',
    'sound-enabled', 'sound-volume', 'sound-pause', 'select-sound', 'remove-sound']) {
    byId(id).disabled = !profile || busy;
  }
  for (const side of eyeSides) {
    byId(`${side}-pupil`).disabled = !profile || busy;
    byId(`${side}-background`).disabled = !profile || busy;
    const config = project?.config[side];
    byId(`${side}-reset`).disabled = busy || (config?.pupilColor == null && config?.backColor == null);
  }
  document.querySelectorAll('[data-edit]').forEach(control => { control.disabled = !profile || busy; });
  updateConnection();
}

function renderProject({
  assets = true, sound = true, preview = true,
} = {}) {
  if (project) {
    profile = readyProfile(project);
    byId('profile-name').textContent = project.name;
    renderForm();
    if (sound) renderSound();
    if (preview) draw();
  }
  if (assets) renderAssets();
  updateControls();
}

function changed(options) {
  renderProject(options);
  saveProject().catch(() => show('localSaveFailed', true));
}

function setLanguage() {
  document.documentElement.lang = language;
  byId('language').value = language;
  document.querySelectorAll('[data-text]').forEach(element => {
    element.textContent = t(element.dataset.text);
  });
  document.querySelectorAll('[data-label]').forEach(element => {
    element.setAttribute('aria-label', t(element.dataset.label));
  });
  show(statusKey, statusError);
  statusDevice(deviceKey);
  statusStorage(storageKey);
  renderProject({ preview: false });
}

function route() {
  const name = ['preview', 'files', 'settings'].find(view => location.hash === `#${view}`) ?? 'preview';
  for (const view of ['preview', 'files', 'settings']) {
    byId(`panel-${view}`).hidden = name !== view;
    if (view === name) byId(`tab-${view}`).setAttribute('aria-current', 'page');
    else byId(`tab-${view}`).removeAttribute('aria-current');
  }
}

window.addEventListener('hashchange', route);
document.querySelectorAll('[data-gaze]').forEach(control => {
  control.addEventListener('click', () => {
    gaze = Number(control.dataset.gaze);
    document.querySelectorAll('[data-gaze]').forEach(item => {
      item.setAttribute('aria-pressed', String(item === control));
    });
    draw();
  });
});

async function readFile(event, action, done = '') {
  const [file] = event.target.files;
  event.target.value = '';
  if (!file || fileBusy || upload) return;
  fileBusy = true;
  updateControls();
  show('loading');
  try {
    await action(file);
    changed();
    show(done);
  } catch (error) {
    showError(error);
  } finally {
    fileBusy = false;
    updateControls();
  }
}

byId('open-zip').addEventListener('click', () => byId('zip-file').click());
byId('zip-file').addEventListener('change', event => readFile(event, async file => {
  if (file.size > 12 * 1024 * 1024) throw new Error('archiveTooLarge');
  project = await importProject(new Uint8Array(await file.arrayBuffer()), file.name);
  location.hash = 'preview';
}, 'imported'));
byId('save-zip').addEventListener('click', () => {
  try {
    download(exportProject(project), `${project.name.replace(/[^\p{L}\p{N}_. -]/gu, '_') || 'Creature Workshop'}.zip`);
  } catch (error) {
    showError(error);
  }
});
byId('template-zip').addEventListener('click', () => {
  if (template) download(exportProject(template), 'Hazel.zip');
  else show('templateUnavailable', true);
});
byId('bitmap-file').addEventListener('change', event => {
  const asset = chosenAsset;
  readFile(event, async file => {
    if (file.size > MAX_PROFILE) throw new Error('profileTooLarge');
    const bytes = new Uint8Array(await file.arrayBuffer());
    readBMP(bytes, asset.lid);
    setAsset(project, asset, bytes);
  });
});
byId('select-sound').addEventListener('click', () => byId('audio-file').click());
byId('audio-file').addEventListener('change', event => readFile(event, async file => {
  setSound(project, await normalizeSound(file));
}));
byId('remove-sound').addEventListener('click', () => {
  setSound(project, null);
  changed({ assets: false, preview: false });
});

byId('eye-radius').addEventListener('change', event => {
  const control = event.target;
  if (!control.value || !control.reportValidity()) {
    renderForm();
    return;
  }
  project.config.eyeRadius = control.valueAsNumber;
  project.config.irisRadius = Math.min(profile.irisRadius, control.valueAsNumber - 1);
  changed({ assets: false, sound: false });
});
byId('iris-radius').addEventListener('change', event => {
  const control = event.target;
  if (!control.value || !control.reportValidity()) {
    renderForm();
    return;
  }
  project.config.irisRadius = control.valueAsNumber;
  changed({ assets: false, sound: false });
});
for (const [id, key] of [['pupil-color', 'pupilColor'], ['back-color', 'backColor']]) {
  byId(id).addEventListener('change', event => {
    project.config[key] = fromHex(event.target.value);
    changed({ assets: false, sound: false });
  });
}
for (const side of eyeSides) {
  for (const [field, key] of [['pupil', 'pupilColor'], ['background', 'backColor']]) {
    byId(`${side}-${field}`).addEventListener('change', event => {
      (project.config[side] ??= {})[key] = fromHex(event.target.value);
      changed({ assets: false, sound: false });
    });
  }
  byId(`${side}-reset`).addEventListener('click', () => {
    delete project.config[side].pupilColor;
    delete project.config[side].backColor;
    changed({ assets: false, sound: false });
  });
}
function setSoundOption(key, value) {
  project.config.workshopSound = { ...soundSettings(project.config), [key]: value };
  changed({ assets: false, sound: false, preview: false });
}
byId('sound-enabled').addEventListener('change', event => setSoundOption('enabled', event.target.checked));
byId('sound-volume').addEventListener('input', event => {
  byId('sound-volume-value').value = `${event.target.value} %`;
  byId('sound-player').volume = event.target.valueAsNumber / 100;
});
byId('sound-volume').addEventListener('change', event => setSoundOption('volume', event.target.valueAsNumber));
byId('sound-pause').addEventListener('change', event => {
  const control = event.target;
  if (!control.value || !control.reportValidity()) {
    renderForm();
    return;
  }
  setSoundOption('pause', control.valueAsNumber);
});

byId('language').addEventListener('change', event => {
  language = event.target.value;
  try { localStorage.setItem('workshop-language', language); } catch { /* Works until reload. */ }
  setLanguage();
});
byId('persist').addEventListener('click', async () => {
  try {
    if (!navigator.storage?.persist) {
      statusStorage('storageUnavailable');
      return;
    }
    statusStorage(await navigator.storage.persist() ? 'storageGranted' : 'storageDenied');
  } catch {
    statusStorage('storageUnavailable');
  }
});

const dialog = byId('device-dialog');
function connectDialog() {
  statusDevice(!link.connected && !navigator.bluetooth ? 'bluetoothUnavailable' : '');
  if (!dialog.open) dialog.showModal();
}
byId('connection').addEventListener('click', connectDialog);
byId('choose-device').addEventListener('click', async () => {
  connecting = true;
  statusDevice('connecting');
  updateControls();
  try {
    await link.connect();
    dialog.close();
    show('');
  } catch (error) {
    statusDevice(error.message);
  } finally {
    connecting = false;
    updateControls();
  }
});
byId('disconnect').addEventListener('click', () => {
  link.close();
  dialog.close();
  updateControls();
  show('disconnected');
});

byId('upload').addEventListener('click', async () => {
  if (!link.connected) {
    show('connectFirst');
    connectDialog();
    return;
  }
  const progress = byId('progress');
  const cancel = byId('cancel-upload');
  try {
    const bytes = profilePacket(profile);
    upload = new AbortController();
    updateControls();
    progress.hidden = false;
    progress.removeAttribute('value');
    cancel.hidden = false;
    show('preparing');
    await link.upload(bytes, upload.signal, value => {
      if (value === null) {
        progress.removeAttribute('value');
        cancel.hidden = true;
        show('committing');
      } else {
        progress.value = value;
        show('sending');
      }
    });
    show('saved');
  } catch (error) {
    if (error.name === 'AbortError') show('cancelled');
    else showError(error);
  } finally {
    upload = undefined;
    progress.hidden = true;
    cancel.hidden = true;
    updateControls();
  }
});
byId('cancel-upload').addEventListener('click', () => upload?.abort());

route();
setLanguage();
if (navigator.storage?.persisted) {
  navigator.storage.persisted().then(persisted => {
    if (persisted && storageKey === 'storageHint') statusStorage('storageGranted');
  }).catch(() => {});
}
const [starter, restored] = await Promise.allSettled([makeTemplate(), restoreProject()]);
if (starter.status === 'fulfilled') template = starter.value;
if (restored.status === 'fulfilled' && restored.value) {
  try {
    readyProfile(restored.value);
    project = restored.value;
  } catch { /* Fall back to the untouched Hazel starter for older browser data. */ }
}
if (!project && template) project = structuredClone(template);
if (!project) show('templateUnavailable', true);
fileBusy = false;
renderProject();

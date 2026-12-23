import { crc32, pathName, readZip, writeZip } from './zip.mjs';

export const MAX_PROFILE = 2 * 1024 * 1024;
export const SOUND_RATE = 16000;
export const SOUND_SECONDS = 10;
const MAX_SOURCE_FRAMES = SOUND_RATE * 300;
export const ASSETS = [
  { key: 'irisTexture', label: 'iris', sample: 'iris.bmp' },
  { key: 'scleraTexture', label: 'sclera', sample: 'sclera.bmp' },
  { key: 'upperEyelid', label: 'upper', sample: 'upper.bmp', lid: true },
  { key: 'lowerEyelid', label: 'lower', sample: 'lower.bmp', lid: true },
  { key: 'irisTexture', eye: 'left', label: 'irisLeft', sample: 'iris.bmp' },
  { key: 'scleraTexture', eye: 'left', label: 'scleraLeft', sample: 'sclera.bmp' },
  { key: 'irisTexture', eye: 'right', label: 'irisRight', sample: 'iris.bmp' },
  { key: 'scleraTexture', eye: 'right', label: 'scleraRight', sample: 'sclera.bmp' },
];
const encoder = new TextEncoder();
const decoder = new TextDecoder('utf-8', { fatal: true });

function configObject(value) {
  return value && typeof value === 'object' && !Array.isArray(value);
}

function openConfig(bytes) {
  try {
    const text = decoder.decode(bytes);
    const config = JSON.parse(text.replace(/("(?:[^"\\]|\\.)*")|\/\/[^\r\n]*|\/\*[\s\S]*?\*\//g,
      (match, quoted) => quoted ?? ' '));
    if (!configObject(config) || ['left', 'right', 'workshopSound'].some(
      key => config[key] !== undefined && !configObject(config[key])
    )) throw new Error();
    return config;
  } catch {
    throw new Error('configInvalid');
  }
}

function folder(name) {
  const slash = name.lastIndexOf('/');
  return slash < 0 ? '' : name.slice(0, slash + 1);
}

export function resolveFile(project, reference) {
  if (!reference) return null;
  const name = pathName(reference);
  for (let prefix = folder(project.path);;) {
    const candidate = prefix + name;
    if (project.files.has(candidate)) return { name: candidate, bytes: project.files.get(candidate) };
    if (!prefix) return null;
    prefix = folder(prefix.slice(0, -1));
  }
}

export function assetReference(project, asset) {
  return (asset.eye ? project.config[asset.eye] : project.config)?.[asset.key];
}

export function soundSettings(config) {
  return { enabled: true, volume: 60, pause: 0, ...config.workshopSound };
}

function dropUnused(project, previous) {
  if (!previous || !/^workshop-(?:sound\.wav|(?:iris|sclera|upper|lower)(?:Left|Right)?\.bmp)$/.test(
    previous.name.split('/').at(-1)
  )) return;
  const references = ASSETS.map(asset => assetReference(project, asset));
  references.push(soundSettings(project.config).file);
  if (!references.some(reference => reference && resolveFile(project, reference)?.name === previous.name)) {
    project.files.delete(previous.name);
  }
}

export function setAsset(project, asset, file) {
  const previous = resolveFile(project, assetReference(project, asset));
  const config = asset.eye ? (project.config[asset.eye] ??= {}) : project.config;
  if (file) {
    const name = `workshop-${asset.label}.bmp`;
    project.files.set(folder(project.path) + name, file);
    config[asset.key] = name;
  } else {
    delete config[asset.key];
  }
  dropUnused(project, previous);
}

export function setSound(project, wave) {
  const settings = soundSettings(project.config);
  const previous = resolveFile(project, settings.file);
  delete settings.start;
  delete settings.end;
  if (wave) {
    settings.file = 'workshop-sound.wav';
    project.files.set(folder(project.path) + settings.file, wave);
  } else {
    delete settings.file;
  }
  project.config.workshopSound = settings;
  dropUnused(project, previous);
}

export function readBMP(bytes, isLid = false) {
  const depth = isLid ? 1 : 24;
  const view = new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength);
  if (bytes.length < 54 || bytes[0] !== 66 || bytes[1] !== 77 ||
      view.getUint32(14, true) !== 40 || view.getUint16(26, true) !== 1 ||
      view.getUint16(28, true) !== depth || view.getUint32(30, true) !== 0) {
    throw new Error(isLid ? 'bmpLid' : 'bmpTexture');
  }
  const width = view.getUint32(18, true);
  const height = view.getUint32(22, true);
  const offset = view.getUint32(10, true);
  const stride = Math.ceil(width * depth / 32) * 4;
  if (!width || width > 1024 || !height || height > 512 || offset < (isLid ? 62 : 54) ||
      offset + height * stride > bytes.length || (isLid && (width !== 240 || height !== 240))) {
    throw new Error(isLid ? 'bmpLid' : 'bmpTexture');
  }
  return { bytes, width, height, offset, stride,
    white: isLid && view.getUint32(58, true) > view.getUint32(54, true) };
}

function colorBMP([red, green, blue]) {
  const bytes = new Uint8Array(58);
  const view = new DataView(bytes.buffer);
  bytes.set([66, 77]);
  view.setUint32(2, bytes.length, true);
  view.setUint32(10, 54, true);
  view.setUint32(14, 40, true);
  view.setUint32(18, 1, true);
  view.setUint32(22, 1, true);
  view.setUint16(26, 1, true);
  view.setUint16(28, 24, true);
  view.setUint32(34, 4, true);
  bytes.set([blue, green, red], 54);
  return bytes;
}

function color(value, fallback) {
  const rgb = value ?? fallback;
  if (!Array.isArray(rgb) || rgb.length !== 3 ||
      rgb.some(channel => !Number.isInteger(channel) || channel < 0 || channel > 255)) {
    throw new Error('configValues');
  }
  return rgb;
}

function integer(value, min, max) {
  if (!Number.isInteger(value) || value < min || value > max) throw new Error('configValues');
  return value;
}

export function readyProfile(project) {
  const config = project.config;
  const radius = integer(config.eyeRadius ?? 125, 100, 150);
  const irisRadius = integer(config.irisRadius ?? 60, 1, radius - 1);
  const defaultPupil = color(config.pupilColor, [0, 0, 0]);
  const defaultBackground = color(config.backColor, [140, 40, 20]);
  const eyelidColor = color(config.eyelidColor, [0, 0, 0]);
  const colors = ['left', 'right'].flatMap(eye => [
    color(config[eye]?.pupilColor, defaultPupil),
    color(config[eye]?.backColor, defaultBackground),
  ]);
  const bitmaps = ASSETS.map((asset, index) => {
    const reference = assetReference(project, asset);
    if (reference) {
      const file = resolveFile(project, reference);
      if (!file) throw new Error('fileMissing');
      return readBMP(file.bytes, asset.lid);
    }
    if (asset.lid) return null;
    const key = asset.key.replace('Texture', 'Color');
    const rgb = asset.eye ? config[asset.eye]?.[key] : config[key];
    if (index >= 4 && rgb == null) return null;
    // A solid color can use the same texture path as a bitmap on the ESP32.
    return readBMP(colorBMP(color(rgb, index === 1 ? [235, 231, 210] : [112, 80, 57])));
  });
  const audio = soundSettings(config);
  if (typeof audio.enabled !== 'boolean') throw new Error('configValues');
  integer(audio.volume, 0, 100);
  if (!Number.isFinite(audio.pause) || audio.pause < 0 || audio.pause > 600) throw new Error('configValues');
  const sound = resolveFile(project, audio.file);
  if (audio.file && !sound) throw new Error('fileMissing');
  const source = sound ? wavePCM(sound.bytes) : null;
  const duration = source ? source.length / (SOUND_RATE * 2) : 0;
  const start = source ? audio.start ?? 0 : 0;
  const end = source ? audio.end ?? duration : 0;
  const first = Math.round(start * SOUND_RATE);
  const last = Math.round(end * SOUND_RATE);
  if (source && (!Number.isFinite(start) || !Number.isFinite(end) ||
      start < 0 || end > duration || first >= last)) throw new Error('cropInvalid');
  const pcm = source ? source.subarray(first * 2, last * 2) : null;
  return { radius, irisRadius, colors, eyelidColor, bitmaps, audio, pcm, duration, start, end };
}

function writeTuning(bytes, offset, profile) {
  const view = new DataView(bytes.buffer);
  view.setUint16(offset, profile.radius, true);
  view.setUint16(offset + 2, profile.irisRadius, true);
  bytes.set(profile.colors.flat(), offset + 4);
}

function writeSound(bytes, offset, profile) {
  bytes[offset] = Number(profile.audio.enabled);
  bytes[offset + 1] = profile.audio.volume;
  new DataView(bytes.buffer).setUint32(offset + 4, Math.round(profile.audio.pause * 1000), true);
}

function checkDeviceSound(profile) {
  if (profile.pcm?.length > SOUND_RATE * 2 * SOUND_SECONDS) throw new Error('soundDuration');
}

export function profilePacket(profile) {
  checkDeviceSound(profile);
  const files = [...profile.bitmaps.map(bitmap => bitmap?.bytes), profile.pcm];
  const header = profile.eyelidColor.some(Boolean) ? 76 : 72;
  const length = header + files.reduce((total, bytes) => total + (bytes?.length ?? 0), 0);
  if (length > MAX_PROFILE) throw new Error('profileTooLarge');
  const bytes = new Uint8Array(length);
  const view = new DataView(bytes.buffer);
  bytes.set(encoder.encode(header === 76 ? 'CWP2' : 'CWP1'));
  view.setUint32(4, length, true);
  writeTuning(bytes, 12, profile);
  writeSound(bytes, 28, profile);
  if (header === 76) bytes.set(profile.eyelidColor, 72);
  let cursor = header;
  files.forEach((file, index) => {
    if (!file) return;
    view.setUint32(36 + index * 4, file.length, true);
    bytes.set(file, cursor);
    cursor += file.length;
  });
  view.setUint32(8, crc32(bytes.subarray(12)), true);
  return bytes;
}

export function patchPacket(profile, part) {
  let body;
  if (part === 'tuning') {
    part = 8;
    body = new Uint8Array(19);
    writeTuning(body, 0, profile);
    body.set(profile.eyelidColor, 16);
  } else if (part === 'sound') {
    part = 9;
    checkDeviceSound(profile);
    body = new Uint8Array(8 + (profile.pcm?.length ?? 0));
    writeSound(body, 0, profile);
    if (profile.pcm) body.set(profile.pcm, 8);
  } else {
    body = profile.bitmaps[part]?.bytes ?? new Uint8Array();
  }
  const bytes = new Uint8Array(12 + body.length);
  if (bytes.length > MAX_PROFILE) throw new Error('profileTooLarge');
  bytes.set(encoder.encode('CWD1'));
  bytes[8] = part;
  bytes.set(body, 12);
  new DataView(bytes.buffer).setUint32(4, crc32(bytes.subarray(8)), true);
  return bytes;
}

export async function compressedPacket(bytes) {
  if (typeof CompressionStream === 'undefined' || bytes.length < 128) return bytes;
  const stream = new Blob([bytes]).stream().pipeThrough(new CompressionStream('deflate'));
  const packed = new Uint8Array(await new Response(stream).arrayBuffer());
  if (packed.length + 8 >= bytes.length) return bytes;
  const envelope = new Uint8Array(packed.length + 8);
  envelope.set(encoder.encode('CWZ1'));
  new DataView(envelope.buffer).setUint32(4, bytes.length, true);
  envelope.set(packed, 8);
  return envelope;
}

export function backupName(date = new Date()) {
  const [month, day, hour, minute, second] = [
    date.getMonth() + 1, date.getDate(), date.getHours(), date.getMinutes(), date.getSeconds(),
  ].map(value => String(value).padStart(2, '0'));
  return `${date.getFullYear()}.${month}.${day}_${hour}.${minute}.${second}_DualEye-Backup.ZIP`;
}

export async function makeTemplate() {
  const load = async (path, fallback) => {
    let response = await fetch(path);
    if (!response.ok && fallback) response = await fetch(fallback);
    if (!response.ok) throw new Error('templateUnavailable');
    return new Uint8Array(await response.arrayBuffer());
  };
  const names = ['config.eye', ...ASSETS.slice(0, 4).map(asset => asset.sample)];
  const notices = ['Adafruit-MIT.txt', 'Adafruit-M4-Eyes.md'];
  const [config, ...files] = await Promise.all([
    ...names.map(name => load(`./assets/hazel/${name}`, `../main/assets/hazel/${name}`)),
    ...notices.map(name => load(`./licenses/${name}`, `../licenses/${name}`)),
  ]);
  const paths = [...names.slice(1).map(name => `hazel/${name}`), ...notices.map(name => `licenses/${name}`)];
  return {
    name: 'Hazel',
    path: 'config.eye',
    config: openConfig(config),
    files: new Map(paths.map((path, index) => [path, files[index]])),
  };
}

export async function importProject(bytes, filename) {
  const files = await readZip(bytes);
  const candidates = [...files.keys()].filter(name => /(^|\/)config\.eye$/i.test(name));
  if (candidates.length !== 1) throw new Error('configCount');
  const [path] = candidates;
  const config = openConfig(files.get(path));
  files.delete(path);
  const name = filename.replace(/\.zip$/i, '');
  const project = { name, lastZip: name, path, config, files };
  readyProfile(project);
  return project;
}

export function exportProject(project) {
  readyProfile(project);
  const files = new Map(project.files);
  files.set(project.path, encoder.encode(JSON.stringify(project.config, null, 2) + '\n'));
  return writeZip(files);
}

function wavePCM(bytes) {
  const view = new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength);
  if (bytes.length < 46 || view.getUint32(0) !== 0x52494646 || view.getUint32(8) !== 0x57415645 ||
      view.getUint32(12) !== 0x666d7420 || view.getUint32(16, true) !== 16 ||
      view.getUint16(20, true) !== 1 || view.getUint16(22, true) !== 1 ||
      view.getUint32(24, true) !== SOUND_RATE || view.getUint16(34, true) !== 16 ||
      view.getUint32(36) !== 0x64617461 || view.getUint32(40, true) !== bytes.length - 44 ||
      bytes.length % 2 || bytes.length - 44 > MAX_SOURCE_FRAMES * 2) {
    throw new Error('soundInvalid');
  }
  return bytes.subarray(44);
}

export function wrapPCM(pcm) {
  if (!pcm.length || pcm.length % 2 || pcm.length > MAX_SOURCE_FRAMES * 2) {
    throw new Error('soundSourceTooLarge');
  }
  const wave = new Uint8Array(44 + pcm.length);
  const data = new DataView(wave.buffer);
  wave.set(encoder.encode('RIFF'));
  data.setUint32(4, wave.length - 8, true);
  wave.set(encoder.encode('WAVEfmt '), 8);
  data.setUint32(16, 16, true);
  data.setUint16(20, 1, true);
  data.setUint16(22, 1, true);
  data.setUint32(24, SOUND_RATE, true);
  data.setUint32(28, SOUND_RATE * 2, true);
  data.setUint16(32, 2, true);
  data.setUint16(34, 16, true);
  wave.set(encoder.encode('data'), 36);
  data.setUint32(40, pcm.length, true);
  wave.set(pcm, 44);
  return wave;
}

export async function normalizeSound(file) {
  if (file.size > 12 * 1024 * 1024) throw new Error('soundSourceTooLarge');
  const bytes = await file.arrayBuffer();
  if (/\.pcm$/i.test(file.name)) return wrapPCM(new Uint8Array(bytes));
  let audio;
  try {
    audio = await new OfflineAudioContext(1, 1, SOUND_RATE).decodeAudioData(bytes);
  } catch {
    throw new Error('soundInvalid');
  }
  if (audio.length < 1 || audio.length > MAX_SOURCE_FRAMES) throw new Error('soundSourceTooLarge');
  const pcm = new DataView(new ArrayBuffer(audio.length * 2));
  const channels = Array.from({ length: audio.numberOfChannels }, (_, i) => audio.getChannelData(i));
  for (let frame = 0; frame < audio.length; ++frame) {
    let sample = 0;
    for (const channel of channels) sample += channel[frame];
    sample = Math.max(-1, Math.min(1, sample / channels.length));
    pcm.setInt16(frame * 2, Math.round(sample * (sample < 0 ? 32768 : 32767)), true);
  }
  return wrapPCM(new Uint8Array(pcm.buffer));
}

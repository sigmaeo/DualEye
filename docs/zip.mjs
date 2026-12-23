const encoder = new TextEncoder();
const decoder = new TextDecoder('utf-8', { fatal: true });
const MAX_ZIP = 12 * 1024 * 1024;
const MAX_ENTRIES = 128;
const CRC_TABLE = Uint32Array.from({ length: 256 }, (_, value) => {
  for (let bit = 0; bit < 8; bit++) {
    value = (value >>> 1) ^ ((value & 1) ? 0xedb88320 : 0);
  }
  return value;
});

export function crc32(bytes) {
  let value = 0xffffffff;
  for (const byte of bytes) {
    value = (value >>> 8) ^ CRC_TABLE[(value ^ byte) & 255];
  }
  return (value ^ 0xffffffff) >>> 0;
}

export function pathName(name) {
  if (typeof name !== 'string' || name.length > 512 || /^[\\/]|[:\0-\x1f]/.test(name)) {
    throw new Error('archivePath');
  }
  const parts = name.replaceAll('\\', '/').split('/').filter(part => part && part !== '.');
  if (!parts.length || parts.includes('..')) throw new Error('archivePath');
  return parts.join('/');
}

async function inflate(bytes, size) {
  const stream = new Blob([bytes]).stream().pipeThrough(new DecompressionStream('deflate-raw'));
  const reader = stream.getReader();
  const output = new Uint8Array(size);
  let offset = 0;
  try {
    for (;;) {
      const { done, value } = await reader.read();
      if (done) break;
      if (offset + value.byteLength > size) throw new Error('archiveInvalid');
      output.set(value, offset);
      offset += value.byteLength;
    }
    if (offset !== size) throw new Error('archiveInvalid');
    return output;
  } finally {
    await reader.cancel().catch(() => {});
  }
}

export async function readZip(bytes) {
  if (bytes.length > MAX_ZIP) throw new Error('archiveTooLarge');
  const data = new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength);
  let end = bytes.length - 22;
  const minEnd = Math.max(0, end - 65535);
  for (; end >= minEnd; --end) {
    if (data.getUint32(end, true) === 0x06054b50 &&
        end + 22 + data.getUint16(end + 20, true) === bytes.length) break;
  }
  if (end < minEnd || data.getUint32(end + 4, true) !== 0) throw new Error('archiveInvalid');
  const count = data.getUint16(end + 10, true);
  let cursor = data.getUint32(end + 16, true);
  if (count > MAX_ENTRIES || count !== data.getUint16(end + 8, true) ||
      cursor + data.getUint32(end + 12, true) !== end) throw new Error('archiveInvalid');
  const centralStart = cursor;
  const entries = new Map();
  let total = 0;
  for (let index = 0; index < count; ++index) {
    if (cursor + 46 > end || data.getUint32(cursor, true) !== 0x02014b50) {
      throw new Error('archiveInvalid');
    }
    const flags = data.getUint16(cursor + 8, true);
    const method = data.getUint16(cursor + 10, true);
    const checksum = data.getUint32(cursor + 16, true);
    const packed = data.getUint32(cursor + 20, true);
    const size = data.getUint32(cursor + 24, true);
    const nameSize = data.getUint16(cursor + 28, true);
    const local = data.getUint32(cursor + 42, true);
    const following = cursor + 46 + nameSize + data.getUint16(cursor + 30, true) +
                      data.getUint16(cursor + 32, true);
    if (following > end || local + 30 > centralStart ||
        data.getUint32(local, true) !== 0x04034b50 || flags & 1 ||
        ![0, 8].includes(method) || data.getUint16(cursor + 34, true)) {
      throw new Error('archiveInvalid');
    }
    const original = decoder.decode(bytes.subarray(cursor + 46, cursor + 46 + nameSize));
    const name = pathName(original);
    cursor = following;
    if (original.endsWith('/') || name.startsWith('__MACOSX/') || name.endsWith('.DS_Store')) continue;
    const start = local + 30 + data.getUint16(local + 26, true) + data.getUint16(local + 28, true);
    if (entries.has(name) || start + packed > centralStart || (method === 0 && packed !== size)) {
      throw new Error('archiveInvalid');
    }
    total += size;
    if (total > MAX_ZIP) throw new Error('archiveTooLarge');
    const encoded = bytes.subarray(start, start + packed);
    const file = method === 0 ? encoded.slice() : await inflate(encoded, size);
    if (crc32(file) !== checksum) throw new Error('archiveInvalid');
    entries.set(name, file);
  }
  if (cursor !== end) throw new Error('archiveInvalid');
  return entries;
}

export function writeZip(files) {
  const local = [];
  const central = [];
  let offset = 0;
  let centralSize = 0;
  if (files.size > MAX_ENTRIES) throw new Error('archiveTooLarge');
  for (const [name, bytes] of files) {
    const text = encoder.encode(pathName(name));
    const checksum = crc32(bytes);
    const entry = new Uint8Array(30 + text.length);
    const header = new DataView(entry.buffer);
    header.setUint32(0, 0x04034b50, true);
    header.setUint16(4, 20, true);
    header.setUint16(6, 0x800, true);
    header.setUint16(12, 0x21, true);
    header.setUint32(14, checksum, true);
    header.setUint32(18, bytes.length, true);
    header.setUint32(22, bytes.length, true);
    header.setUint16(26, text.length, true);
    entry.set(text, 30);
    local.push(entry, bytes);

    const record = new Uint8Array(46 + text.length);
    const directory = new DataView(record.buffer);
    directory.setUint32(0, 0x02014b50, true);
    directory.setUint16(4, 20, true);
    record.set(entry.subarray(4, 30), 6);
    directory.setUint32(42, offset, true);
    record.set(text, 46);
    central.push(record);
    centralSize += record.length;
    offset += entry.length + bytes.length;
    if (offset + centralSize + 22 > MAX_ZIP) throw new Error('archiveTooLarge');
  }
  const end = new DataView(new ArrayBuffer(22));
  end.setUint32(0, 0x06054b50, true);
  end.setUint16(8, files.size, true);
  end.setUint16(10, files.size, true);
  end.setUint32(12, centralSize, true);
  end.setUint32(16, offset, true);
  return new Blob([...local, ...central, end], { type: 'application/zip' });
}

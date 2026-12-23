import { compressedPacket } from './profile.mjs';

const uuid = id => `7d09610${id}-afc3-4b44-b3e9-75bc20919a10`;
const STATE = { idle: 0, preparing: 1, receiving: 2, committing: 3, saved: 4, failed: 5 };
const wait = milliseconds => new Promise(resolve => setTimeout(resolve, milliseconds));

export class WorkshopLink {
  constructor(onDisconnect) {
    this.onDisconnect = onDisconnect;
  }

  get connected() {
    return !!this.control && this.device?.gatt.connected;
  }

  async connect() {
    if (!navigator.bluetooth) throw new Error('bluetoothUnavailable');
    let device;
    try {
      device = await navigator.bluetooth.requestDevice({ filters: [{ services: [uuid(1)] }] });
    } catch (error) {
      throw new Error(error.name === 'NotFoundError' ? 'deviceNotSelected' : 'bluetoothPermission');
    }
    this.device = device;
    this.listener = () => {
      this.close();
      this.onDisconnect();
    };
    device.addEventListener('gattserverdisconnected', this.listener);
    try {
      const server = await device.gatt.connect();
      const service = await server.getPrimaryService(uuid(1));
      this.status = await service.getCharacteristic(uuid(2));
      this.control = await service.getCharacteristic(uuid(3));
      // Start the encrypted link and any Android pairing prompt before uploading.
      await this.control.writeValueWithResponse(Uint8Array.of(0));
      await this.readStatus();
      this.supportsLive = await this.probe(8);
      this.supportsParts = await this.probe(9);
    } catch (error) {
      this.close();
      throw new Error(error.message === 'protocolError' ? 'protocolError' : 'connectionError');
    }
  }

  close() {
    this.device?.removeEventListener('gattserverdisconnected', this.listener);
    this.device?.gatt.disconnect();
    this.device = null;
    this.control = null;
    this.status = null;
    this.supportsLive = false;
    this.supportsParts = false;
  }

  async probe(opcode) {
    try {
      await this.control.writeValueWithResponse(Uint8Array.of(opcode));
      return true;
    } catch (error) {
      if (!this.connected) throw error;
      return false;
    }
  }

  async liveCommand(packet) {
    if (!this.connected) throw new Error('disconnected');
    if (!this.supportsLive) throw new Error('liveUnsupported');
    try {
      await this.control.writeValueWithResponse(packet);
    } catch {
      throw new Error(this.connected ? 'liveError' : 'disconnected');
    }
  }

  liveMode(mode) {
    return this.liveCommand(Uint8Array.of(5, mode));
  }

  look(mask, x, y) {
    const packet = new DataView(new ArrayBuffer(6));
    packet.setUint8(0, 6);
    packet.setUint8(1, mask);
    packet.setInt16(2, x, true);
    packet.setInt16(4, y, true);
    return this.liveCommand(packet);
  }

  blink(mask) {
    return this.liveCommand(Uint8Array.of(7, mask));
  }

  async readStatus() {
    if (!this.connected || !this.status) throw new Error('disconnected');
    const value = await this.status.readValue();
    if (value.byteLength !== 8 || value.getUint8(0) !== 1) throw new Error('protocolError');
    const chunk = value.getUint16(2, true);
    const max = value.getUint32(4, true);
    if (chunk < 20 || chunk > 244 || max < 72) throw new Error('protocolError');
    return { state: value.getUint8(1), chunk, max };
  }

  async waitFor(expected, pending, signal) {
    const end = performance.now() + 20000;
    while (performance.now() < end) {
      signal.throwIfAborted();
      const status = await this.readStatus();
      if (status.state === expected) return status;
      if (status.state !== pending) throw new Error('firmwareRejected');
      await wait(120);
    }
    throw new Error('transferTimeout');
  }

  async upload(bytes, signal, progress) {
    const status = await this.readStatus();
    if (bytes.length > status.max) throw new Error('profileTooLarge');
    const legacy = bytes[2] === 80 && bytes[3] === 49; // CWP1
    if (!this.supportsParts && !legacy) throw new Error('partsUnsupported');
    if (this.supportsParts) bytes = await compressedPacket(bytes).catch(() => bytes);
    const control = this.control;
    const header = new DataView(new ArrayBuffer(5));
    header.setUint8(0, 1);
    header.setUint32(1, bytes.length, true);
    let started = false;
    try {
      signal.throwIfAborted();
      await control.writeValueWithResponse(header);
      started = true;
      const { chunk } = await this.waitFor(STATE.receiving, STATE.preparing, signal);
      for (let offset = 0; offset < bytes.length;) {
        signal.throwIfAborted();
        const payload = bytes.subarray(offset, offset + chunk - 5);
        const packet = new Uint8Array(5 + payload.length);
        packet[0] = 2;
        new DataView(packet.buffer).setUint32(1, offset, true);
        packet.set(payload, 5);
        await control.writeValueWithResponse(packet);
        offset += payload.length;
        progress(offset / bytes.length);
      }
      signal.throwIfAborted();
      progress(null);
      await control.writeValueWithResponse(Uint8Array.of(3));
      await this.waitFor(STATE.saved, STATE.committing, signal);
    } catch (error) {
      if (started && this.connected) await control.writeValueWithResponse(Uint8Array.of(4)).catch(() => {});
      if (error.name === 'AbortError') throw error;
      if (['firmwareRejected', 'transferTimeout', 'protocolError'].includes(error.message)) throw error;
      throw new Error(this.connected ? 'transferError' : 'disconnected');
    }
  }
}

export function setupRemote(link, t, report) {
  const section = document.getElementById('panel-remote');
  const modes = [...section.querySelectorAll('[data-mode]')];
  const pads = [...section.querySelectorAll('[data-mask]')];
  const groups = [...section.querySelectorAll('[data-pad-group]')];
  const positions = new Map();
  const pending = new Map();
  const center = { x: 0, y: 0 };
  let mode = 0;
  let requested = 0;
  let revision = 0;
  let serial = Promise.resolve();
  let pumping = false;
  let locked = false;

  function queued(action) {
    const next = serial.then(action);
    serial = next.catch(() => {});
    return next;
  }

  function draw() {
    for (const pad of pads) {
      const position = positions.get(Number(pad.dataset.mask)) ?? center;
      pad.style.setProperty('--pad-x', `${50 + position.x / 20}%`);
      pad.style.setProperty('--pad-y', `${50 + position.y / 20}%`);
    }
    for (const button of modes) {
      button.disabled = !link.connected || !link.supportsLive || requested !== mode || locked;
      button.setAttribute('aria-pressed', String(Number(button.dataset.mode) === mode));
    }
    section.querySelector('#remote-pads').hidden = mode === 0;
    for (const group of groups) group.hidden = mode === 1 ? group.dataset.padGroup !== '3' : group.dataset.padGroup === '3';
    const status = section.querySelector('#remote-status');
    status.textContent = t(!link.connected ? 'remoteConnect' : !link.supportsLive ? 'liveUnsupported' :
      requested !== mode ? 'remoteChanging' : mode ? 'remoteDrag' : 'remoteReady');
  }

  function switchMode(nextMode) {
    if (nextMode === requested) return serial;
    requested = nextMode;
    pending.clear();
    const token = ++revision;
    draw();
    return queued(async () => {
      if (token !== revision) return;
      await link.liveMode(nextMode);
      if (token !== revision) return;
      if (mode === 0 || nextMode === 0) positions.clear();
      else if (nextMode === 1) {
        const left = positions.get(1) ?? center;
        const right = positions.get(2) ?? center;
        positions.set(3, { x: (left.x + right.x) / 2, y: (left.y + right.y) / 2 });
      } else {
        const both = positions.get(3) ?? center;
        positions.set(1, both);
        positions.set(2, both);
      }
      mode = nextMode;
      draw();
    }).catch(error => {
      if (token !== revision) return;
      requested = mode;
      draw();
      report(error);
      throw error;
    });
  }

  function usable() { return mode !== 0 && mode === requested && !locked; }
  function pump() {
    if (pumping || !pending.size || !usable()) return;
    pumping = true;
    const token = revision;
    queued(async () => {
      if (token !== revision || !usable()) return;
      const [mask, position] = pending.entries().next().value ?? [];
      if (position) {
        pending.delete(mask);
        await link.look(mask, position.x, position.y);
      }
    }).catch(error => {
      pending.clear();
      report(error);
    }).finally(() => {
      pumping = false;
      if (pending.size) requestAnimationFrame(pump);
    });
  }

  function position(mask, x, y) {
    if (!usable()) return;
    const cap = value => Math.round(Math.max(-1000, Math.min(1000, value)));
    const next = { x: cap(x), y: cap(y) };
    positions.set(mask, next);
    pending.set(mask, next);
    const pad = pads.find(pad => Number(pad.dataset.mask) === mask);
    pad.style.setProperty('--pad-x', `${50 + next.x / 20}%`);
    pad.style.setProperty('--pad-y', `${50 + next.y / 20}%`);
    pump();
  }

  for (const button of modes) {
    button.addEventListener('click', () => switchMode(Number(button.dataset.mode)).catch(() => {}));
  }
  for (const pad of pads) {
    const mask = Number(pad.dataset.mask);
    const touch = event => {
      const rect = pad.getBoundingClientRect();
      position(mask, ((event.clientX - rect.left) / rect.width - 0.5) * 2000,
        ((event.clientY - rect.top) / rect.height - 0.5) * 2000);
    };
    pad.addEventListener('pointerdown', event => { pad.setPointerCapture(event.pointerId); touch(event); });
    pad.addEventListener('pointermove', event => { if (pad.hasPointerCapture(event.pointerId)) touch(event); });
    pad.addEventListener('pointerup', touch);
    pad.addEventListener('keydown', event => {
      const step = { ArrowLeft: [-100, 0], ArrowRight: [100, 0], ArrowUp: [0, -100], ArrowDown: [0, 100] }[event.key];
      if (!step && event.key !== 'Home') return;
      event.preventDefault();
      const current = positions.get(mask) ?? center;
      if (step) position(mask, current.x + step[0], current.y + step[1]);
      else position(mask, 0, 0);
    });
  }
  for (const button of section.querySelectorAll('[data-blink]')) {
    button.addEventListener('click', () => {
      const token = revision;
      queued(() => {
        if (usable() && token === revision) return link.blink(Number(button.dataset.blink));
      }).catch(report);
    });
  }
  return {
    draw(busy = locked) { locked = busy; draw(); },
    stop() { return switchMode(0); },
    reset() {
      ++revision;
      requested = mode = 0;
      pending.clear();
      positions.clear();
      draw();
    },
  };
}

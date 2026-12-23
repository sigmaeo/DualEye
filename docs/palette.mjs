const defaultPalette = ['#F04460', '#FF793F', '#F6CD5A', '#9DEE51', '#52F49D', '#42D6EA', '#5298FF', '#997DFF',
  '#E277F4', '#FFABD5', '#B46A45', '#82A989', '#BABFC4', '#FFFFFF', '#565E59', '#000000'];
const isHex = value => /^#[0-9A-F]{6}$/i.test(value);
const clamp = value => Math.max(0, Math.min(1, value));

export function toHex(rgb) {
  return '#' + rgb.map(value => value.toString(16).padStart(2, '0')).join('').toUpperCase();
}

function fromHex(hex) {
  return [1, 3, 5].map(offset => Number.parseInt(hex.slice(offset, offset + 2), 16));
}

function hsvToHex(h, s, v) {
  return toHex([5, 3, 1].map(n => {
    const k = (n + h / 60) % 6;
    return Math.round(255 * v * (1 - s * Math.max(0, Math.min(k, 4 - k, 1))));
  }));
}

function hexToHsv(hex, hue) {
  const [r, g, b] = fromHex(hex).map(channel => channel / 255);
  const max = Math.max(r, g, b);
  const delta = max - Math.min(r, g, b);
  if (delta) {
    const sector = max === r ? (g - b) / delta : max === g ? 2 + (b - r) / delta : 4 + (r - g) / delta;
    hue = (60 * sector + 360) % 360;
  }
  return [hue, max ? delta / max : 0, max];
}

export function setupPalette(t) {
  const id = name => document.getElementById(name);
  const dialog = id('color-dialog');
  const area = id('color-area');
  const hexInput = id('hex');
  const hueInput = id('hue');
  let hex, hsv, apply;
  let recent = [];
  try {
    const cached = JSON.parse(localStorage.getItem('workshop-colors'));
    if (Array.isArray(cached)) recent = cached.filter(isHex).slice(0, 8);
  } catch { /* The preset palette is always available. */ }

  function draw() {
    const [hue, saturation, brightness] = hsv;
    hexInput.value = hex;
    hexInput.setCustomValidity('');
    hueInput.value = Math.floor(hue);
    area.style.setProperty('--hue', hue);
    id('color-target').style.left = `${100 * saturation}%`;
    id('color-target').style.top = `${100 * (1 - brightness)}%`;
    for (const swatch of dialog.querySelectorAll('.swatch')) {
      swatch.setAttribute('aria-pressed', String(swatch.title === hex));
    }
  }

  function choose(value) {
    hex = value.toUpperCase();
    hsv = hexToHsv(hex, hsv[0]);
    draw();
  }

  function swatch(value) {
    const button = document.createElement('button');
    button.type = 'button';
    button.className = 'swatch';
    button.title = value;
    button.setAttribute('aria-label', value);
    button.style.setProperty('--swatch', value);
    button.addEventListener('click', () => choose(value));
    return button;
  }

  id('palette').replaceChildren(...defaultPalette.map(swatch));
  hueInput.addEventListener('input', () => {
    hsv[0] = hueInput.valueAsNumber;
    hex = hsvToHex(...hsv);
    draw();
  });
  hexInput.addEventListener('input', () => {
    hexInput.setCustomValidity(isHex(hexInput.value) ? '' : t('hexInvalid'));
    if (isHex(hexInput.value)) choose(hexInput.value);
  });
  hexInput.addEventListener('keydown', event => {
    if (event.key === 'Enter') id('apply-color').click();
  });
  function point(event) {
    const rect = area.getBoundingClientRect();
    hsv[1] = clamp((event.clientX - rect.left) / rect.width);
    hsv[2] = 1 - clamp((event.clientY - rect.top) / rect.height);
    hex = hsvToHex(...hsv);
    draw();
  }
  area.addEventListener('pointerdown', event => {
    area.setPointerCapture(event.pointerId);
    point(event);
  });
  area.addEventListener('pointermove', event => {
    if (area.hasPointerCapture(event.pointerId)) point(event);
  });
  id('apply-color').addEventListener('click', () => {
    if (!hexInput.reportValidity()) return;
    recent = [hex, ...recent.filter(value => value !== hex)].slice(0, 8);
    try { localStorage.setItem('workshop-colors', JSON.stringify(recent)); } catch {}
    apply(fromHex(hex));
    dialog.close();
  });
  return (label, initial, commit) => {
    apply = commit;
    hsv = [0, 0, 0];
    id('color-title').textContent = label;
    if (recent.length) {
      id('recent-colors').replaceChildren(...recent.map(swatch));
    } else {
      const empty = document.createElement('small');
      empty.textContent = t('noRecent');
      id('recent-colors').replaceChildren(empty);
    }
    choose(initial);
    dialog.showModal();
  };
}

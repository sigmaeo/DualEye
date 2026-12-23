const SIZE = 240;
const CENTER = SIZE / 2;
const MAP_RADIUS = 236;
const STEPS = 1024;
const rgb565 = (red, green, blue) => {
  const r = red & 248, g = green & 252, b = blue & 248;
  return ((r | r >> 5) << 16) | ((g | g >> 6) << 8) | (b | b >> 5);
};

function texture(bitmap) {
  const { bytes, width, height, offset, stride } = bitmap;
  const pixels = new Uint32Array(width * height);
  for (let y = 0; y < height; ++y) {
    let input = offset + (height - 1 - y) * stride;
    for (let x = 0; x < width; ++x, input += 3) {
      pixels[y * width + x] = rgb565(bytes[input + 2], bytes[input + 1], bytes[input]);
    }
  }
  return { width, height, pixels };
}

function lid(bitmap, fallback) {
  if (!bitmap) return null;
  const { bytes, offset, stride, white } = bitmap;
  const min = new Uint8Array(SIZE).fill(fallback);
  const max = new Uint8Array(SIZE).fill(fallback);
  for (let x = 0; x < SIZE; ++x) {
    let first = SIZE;
    for (let y = 0; y < SIZE; ++y) {
      const byte = bytes[offset + y * stride + (x >> 3)];
      if (Boolean(byte >> (7 - x % 8) & 1) === white) {
        if (first === SIZE) first = y;
        max[x] = y;
      }
    }
    if (first < SIZE) min[x] = first;
  }
  return { min, max };
}

export function renderEyes(canvases, profile, gaze) {
  const eyes = profile.bitmaps.map((bitmap, index) =>
    index === 2 || index === 3 ? null : bitmap && texture(bitmap));
  const upper = lid(profile.bitmaps[2], SIZE - 1);
  const lower = lid(profile.bitmaps[3], 0);
  const { radius, irisRadius } = profile;
  const lidColor = rgb565(...profile.eyelidColor);
  const halfPi = Math.PI / 2;
  const irisMapRadius = Math.asin(irisRadius / radius) / halfPi * MAP_RADIUS;

  canvases.forEach((canvas, eye) => {
    const iris = eyes[4 + 2 * eye] ?? eyes[0];
    const sclera = eyes[5 + 2 * eye] ?? eyes[1];
    const pupil = rgb565(...profile.colors[eye * 2]);
    const background = rgb565(...profile.colors[eye * 2 + 1]);
    const offsetX = -gaze + (eye === 0 ? -7 : 7);
    const clip = value => Math.max(0, Math.min(SIZE - 1, value));
    const gazeX = clip(CENTER + Math.trunc(-Math.sin(offsetX / MAP_RADIUS) * halfPi * radius));
    const lidX = eye === 0 ? gazeX : SIZE - 1 - gazeX;
    const lidY = CENTER + Math.trunc(irisRadius / 2);
    const lidRange = upper ? upper.max[lidX] - upper.min[lidX] : 0;
    const open = !upper ? 0 : lidRange > 0 ?
      Math.max(0, Math.min(1, (lidY - upper.min[lidX]) / lidRange)) : Number(lidY >= upper.max[lidX]);
    const top = new Uint8Array(SIZE).fill(SIZE - 1);
    const bottom = new Uint8Array(SIZE);
    for (let x = 0; x < SIZE; ++x) {
      const index = eye === 0 ? x : SIZE - 1 - x;
      if (upper) top[x] = upper.min[index] + Math.round(open * (upper.max[index] - upper.min[index]));
      if (lower) bottom[x] = lower.max[index] + Math.round((1 - open) * (lower.min[index] - lower.max[index]));
    }
    const canvasContext = canvas.getContext('2d', { alpha: false });
    const image = canvasContext.createImageData(SIZE, SIZE);
    const pupilScale = Math.trunc(iris.height * 256 / 0.625);
    for (let row = 0; row < SIZE; ++row) {
      const dy = CENTER - row - 0.5;
      const y = SIZE - 1 - row;
      for (let x = 0; x < SIZE; ++x) {
        const dx = x + 0.5 - CENTER;
        const length = Math.hypot(dx, dy);
        const exposed = y >= bottom[x] && y <= top[x] && bottom[x] < top[x];
        let pixel = !exposed && length <= CENTER ? lidColor : 0;
        if (exposed && length <= radius) {
          const scale = Math.asin(length / radius) / halfPi * MAP_RADIUS / length;
          const mx = Math.trunc(dx * scale + MAP_RADIUS) + offsetX + 0.5 - MAP_RADIUS;
          const my = Math.trunc(dy * scale + MAP_RADIUS) + 0.5 - MAP_RADIUS;
          const distance = Math.hypot(mx, my);
          pixel = background;
          if (distance <= MAP_RADIUS) {
            const angle = Math.trunc((Math.atan2(mx, my) + 2 * Math.PI) * STEPS / (2 * Math.PI)) & (STEPS - 1);
            if (distance > irisMapRadius) {
              const radial = Math.trunc(127 * (MAP_RADIUS - distance) / (MAP_RADIUS - irisMapRadius));
              pixel = sclera.pixels[Math.floor(angle * sclera.width / STEPS) +
                                    Math.floor(radial * sclera.height / 128) * sclera.width];
            } else {
              const radial = Math.trunc(-127 * (irisMapRadius - distance) / irisMapRadius) - 1;
              const ty = Math.floor(-radial * pupilScale / 32768);
              pixel = ty < iris.height ? iris.pixels[Math.floor(angle * iris.width / STEPS) + ty * iris.width] : pupil;
            }
          }
        }
        const index = (row * SIZE + x) * 4;
        image.data[index] = pixel >> 16;
        image.data[index + 1] = (pixel >> 8) & 255;
        image.data[index + 2] = pixel & 255;
        image.data[index + 3] = 255;
      }
    }
    canvasContext.putImageData(image, 0, 0);
  });
}

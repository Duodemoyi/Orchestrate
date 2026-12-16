import {
  Ctx,
  Alloy,
  cos,
  sin,
  tau,
  phase,
  ease,
  pulse,
  stops,
  ray,
  oval,
  disk,
  poly,
  jewel,
  star,
} from "./lens";

// Local instrument frame: Z roll, Y yaw, X pitch. Keep the projected
// normal too, so that the edge and face separate as the ring tips.
export function axes(roll: number, yaw: number, pitch: number) {
  const a = cos(roll),
    b = sin(roll),
    y = cos(yaw),
    u = sin(yaw),
    v = cos(pitch),
    w = sin(pitch);
  const xx = a * y,
    xy = b * y,
    yx = a * u * w - b * v,
    yy = b * u * w + a * v,
    zx = a * u * v + b * w,
    zy = b * u * v - a * w;
  return {
    xx,
    xy,
    yx,
    yy,
    zx,
    zy,
    project: (x: number, h: number, z = 0) => ({
      x: x * xx + h * yx + zx * z,
      y: x * xy + h * yy + zy * z,
    }),
    apply: (c: Ctx, z = 0) => c.transform(xx, xy, yx, yy, zx * z, zy * z),
  };
}
type Axis = ReturnType<typeof axes>;

function metal(c: Ctx, m: Alloy, angle: number) {
  const g = c.createConicGradient(angle, 0, 0);
  return stops(g, [
    m.mid,
    m.light,
    m.hot,
    m.gold,
    m.deep,
    m.mid,
    m.high,
    m.hot,
    m.light,
    m.mid,
    m.deep,
    m.gold,
    m.high,
    m.light,
    m.mid,
    m.deep,
    m.mid,
  ]);
}
function rim(
  c: Ctx,
  m: Alloy,
  ax: Axis,
  r: number,
  w: number,
  shine: number,
  sweep: number,
) {
  if (sweep <= 0.005) return;
  c.save();
  const start = -tau * 0.32,
    end = start + tau * sweep;
  const arc = (d: number, width: number, ink: string | CanvasGradient) =>
    oval(c, 0, 0, d, d, ink, width, 0, start, end);
  // Cast edge with two narrow reflection lines, then a polished face.
  for (const z of [-8, -6, -3]) {
    c.save();
    ax.apply(c, z);
    arc(r, w + 0.8, z === -8 ? m.dark : z === -6 ? m.mid : m.deep);
    c.restore();
  }
  ax.apply(c);
  arc(r, w + 1.7, m.dark);
  arc(r, w, metal(c, m, shine + 0.37));
  arc(r, w * 0.72, m.deep);
  arc(r, w * 0.62, metal(c, m, shine));
  arc(r + w * 0.27, 0.86, m.high);
  arc(r - w * 0.32, 0.85, m.dark);
  arc(r + w * 0.44, 0.51, m.hot);
  c.restore();
}
function crown(c: Ctx, m: Alloy, x: number, y: number, r: number) {
  c.save();
  c.translate(x, y);
  c.scale(r, r);
  const ink = stops(c.createLinearGradient(-0.63, -0.5, 0.63, 0.5), [
    m.deep,
    m.mid,
    m.high,
    m.gold,
    m.deep,
  ]);
  poly(
    c,
    [
      0, -1.32, 0.22, -0.36, 0.74, 0, 0.21, 0.32, 0, 1.2, -0.21, 0.32, -0.74, 0,
      -0.22, -0.36,
    ],
    ink,
    m.dark,
    0.058,
  );
  poly(c, [0, -1.26, 0, -0.28, -0.61, 0, -0.19, -0.36], m.high);
  poly(c, [0, -1.26, 0, -0.28, 0.61, 0, 0.19, -0.36], m.mid);
  poly(c, [0, -0.56, 0.373, 0, 0, 0.57, -0.373, 0], "#123863", m.high, 0.072);
  poly(c, [0, -0.51, 0.31, 0, 0, 0.48], "#268bc9");
  poly(c, [0, -0.51, 0, 0.09, -0.32, 0], "#a4f2ff");
  poly(c, [0, 0.09, 0.31, 0, 0, 0.48], "#62c6f8");
  c.restore();
}
function needle(c: Ctx, m: Alloy, length: number, angle: number, w: number) {
  c.save();
  c.rotate(angle);
  c.scale(w, length / 100);
  const g = stops(c.createLinearGradient(-9, 0, 9, 0), [
    m.dark,
    m.gold,
    m.high,
    m.mid,
    m.deep,
  ]);
  poly(
    c,
    [
      -2, 23, -3, -31, -7, -44, -5, -60, -1.8, -71, 0, -104, 1.8, -71, 5, -60,
      7, -44, 3, -31, 2, 23,
    ],
    g,
    m.dark,
    1.32,
  );
  poly(c, [-1, -64, 0, -101, 1, -64, 0, -49], m.high);
  poly(c, [0, -64, 4.3, -48, 0, -33, -4.3, -48], m.deep, m.high, 0.88);
  poly(c, [0, -57, 2.5, -48, 0, -39, -2.5, -48], m.face);
  disk(c, 0, -68, 3, m.deep);
  disk(c, -0.6, -68.8, 1.52, m.high);
  c.restore();
}
function rose(c: Ctx, m: Alloy) {
  c.save();
  for (let i = 0; i < 16; i++) {
    const len = i % 2 ? 33 : i % 4 ? 49 : 64,
      w = i % 2 ? 3.5 : 6;
    poly(c, [0, -len, w, -14, 0, -8, -w, -14], m.gold, m.deep, 1.2);
    poly(c, [0, -len + 3, 0, -10, -w + 0.55, -14], m.high);
    poly(c, [0, -len + 3, 0, -10, w - 0.35, -14], m.mid);
    c.rotate(tau / 16);
  }
  c.restore();
}
const hours = [
  "XII",
  "I",
  "II",
  "III",
  "IV",
  "V",
  "VI",
  "VII",
  "VIII",
  "IX",
  "X",
  "XI",
];
function chapter(c: Ctx, m: Alloy, t: number, shine: number) {
  c.save();
  const p = phase(t, 0.7, 2.83);
  c.rotate(-2.06 * (1 - p));
  const satin = metal(c, m, shine);
  oval(c, 0, 0, 145, 145, satin, 5.1);
  oval(c, 0, 0, 144, 144, m.deep, 1.3);
  oval(c, 0, 0, 138, 138, m.mid, 1.4);
  oval(c, 0, 0, 109, 109, m.gold, 1.22);
  for (let i = 0; i < 120; i++) {
    c.rotate(tau / 120);
    if (i % 10 === 9) {
      ray(c, 0, -145, 0, -135, m.deep, 3);
      disk(c, 0, -142, 2.25, m.high);
      disk(c, 0, -142, 1.3, m.deep);
    } else
      ray(
        c,
        0,
        -144,
        0,
        i % 2 ? -137 : -140,
        i % 2 ? m.deep : m.mid,
        i % 2 ? 1.36 : 0.9,
      );
  }
  c.fillStyle = m.deep;
  c.textAlign = "center";
  c.textBaseline = "middle";
  c.font = 'bold 21px "Baskerville Old Face", "Times New Roman", serif';
  for (let i = 0; i < 12; i++) {
    c.save();
    c.globalAlpha *= phase(t, 0.79 + i * 0.042, 1.32 + i * 0.042);
    c.rotate((i * tau) / 12);
    c.fillStyle = m.high;
    c.fillText(hours[i], 0.7, -121.4);
    c.fillStyle = m.dark;
    c.fillText(hours[i], 0, -122.6);
    star(c, 0, -109.5, 4, m.mid);
    c.restore();
  }
  c.restore();
}
export function mechanism(c: Ctx, m: Alloy, t: number) {
  const turn = phase(t, 0.27, 3.36),
    move = phase(t, 0.79, 3.43),
    clock = phase(t, 0.56, 3.03);
  const shine = 0.26 + 1.12 * (1 - turn) + 0.2 * pulse(t, 2.41, 3.21, 4.42);
  const ax = axes(
    -0.113 - 0.84 * (1 - turn),
    0.53 + 0.84 * (1 - turn),
    0.18 + 0.4 * (1 - turn),
  );
  const dial = axes(
    -0.113 + 0.7 * (1 - clock),
    0.435 - 1.39 * (1 - clock),
    0.16 + 0.64 * (1 - clock),
  );
  c.save();
  c.globalAlpha *= phase(t, 0.18, 0.79);
  rim(c, m, ax, 183, 13, shine, phase(t, 0.13, 1.5));
  c.save();
  ax.apply(c);
  const spin = phase(t, 0.36, 2.93);
  c.rotate((1 - spin) * 2.83);
  for (let i = 0; i < 48; i++) {
    c.rotate(tau / 48);
    c.save();
    c.globalAlpha *= phase(t, 0.59, 1.28);
    if (i % 3 === 2) {
      poly(c, [0, -185, 4.8, -183, 0, -181, -4.8, -183], m.mid, m.deep, 0.63);
      disk(c, -0.15, -183.4, 0.94, m.high);
    } else disk(c, 0, -183, 0.86, m.deep);
    c.restore();
  }
  c.globalAlpha *= phase(t, 0.82, 1.43);
  crown(c, m, 0, -183, 21);
  crown(c, m, 0, 183, 18);
  c.rotate(tau * 0.25);
  crown(c, m, 0, -183, 12);
  crown(c, m, 0, 183, 12);
  c.restore();
  c.restore();

  c.save();
  c.globalAlpha *= phase(t, 0.5, 1.08);
  rim(c, m, dial, 158, 9, shine + 0.5, phase(t, 0.46, 1.41));
  c.save();
  dial.apply(c, -2);
  // Clear enamel under the chapter ring.
  const wash = stops(c.createLinearGradient(-73, -138, 87, 128), [
    m.light + "52",
    m.hot + "75",
    m.face + "44",
    m.hot + "82",
    m.gold + "3c",
  ]);
  disk(c, 0, 0, 153, wash);
  c.globalAlpha *= phase(t, 0.66, 1.19);
  chapter(c, m, t, shine);
  c.rotate(-1.03 * (1 - move));
  for (let i = 0; i < 4; i++) {
    c.rotate(tau / 4);
    ray(c, 0, -107, 0, -16, m.deep, 2.85);
    ray(c, -0.2, -106, -0.2, -16, m.light, 1.1);
    poly(c, [0, -105, 3.8, -82, 0, -78, -3.8, -82], m.light, m.deep, 1.05);
    disk(c, 0, -82, 1.62, m.deep);
  }
  c.restore();
  c.save();
  dial.apply(c, 2);
  c.globalAlpha *= phase(t, 0.64, 1.11);
  c.save();
  c.rotate(1.4 * (1 - move));
  const spread = phase(t, 0.62, 2.03);
  c.scale(spread, spread);
  rose(c, m);
  c.restore();
  const wind = phase(t, 0.78, 2.79, ease);
  const catchup = phase(t, 1.08, 2.99, ease);
  needle(c, m, 86, -0.852 - 2.74 * (1 - wind), 1.2);
  needle(c, m, 101, 1.06 - 5.58 * (1 - catchup), 0.87);
  disk(c, 0, 0, 15.2, m.deep);
  disk(c, 0, 0, 13.6, metal(c, m, shine));
  jewel(c, 0, 0, 9.1, m);
  c.restore();
  c.restore();
  const theta = (1 - spin) * 2.83;
  return ax.project(183 * sin(theta), -183 * cos(theta));
}

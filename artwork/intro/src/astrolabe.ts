import {
  Ctx,
  Alloy,
  cos,
  sin,
  tau,
  phase,
  pulse,
  brass,
  steel,
  stops,
  ray,
  oval,
  disk,
  star,
  jewel,
  shine,
  halo,
  soft,
  linear,
} from "./lens";
import { mechanism } from "./watch";

function equator(c: Ctx, m: Alloy, t: number, mist: boolean, front: boolean) {
  const unfurl = phase(t, 0.29, 2.36);
  const tilted = phase(t, 0.57, 3.43);
  const a = -0.229 + 1.13 * (1 - tilted);
  const w = 222 + 5 * unfurl;
  const h = 72 + 119 * (1 - tilted);
  const angle = (1 - phase(t, 0.11, 3.54, soft)) * tau * 1.06 + 0.379;
  const start = front ? 0 : tau / 2;
  c.save();
  c.rotate(a);
  c.globalAlpha *= phase(t, 0.24, 0.99);
  const metal = stops(c.createLinearGradient(-w, 0, w, 0), [
    m.mid,
    m.high,
    m.light,
    m.mid,
    m.deep,
    m.gold,
    m.high,
    m.hot,
    m.gold,
    m.deep,
    m.light,
  ]);
  const edge = stops(c.createLinearGradient(-w, -h, w, h), [
    m.dark,
    m.mid,
    m.deep,
    m.gold,
    m.deep,
    m.mid,
    m.dark,
  ]);
  const arc = (
    r: number,
    b: number,
    y: number,
    width: number,
    ink: string | CanvasGradient,
  ) => oval(c, 0, y, r, b, ink, width, 0, start, start + tau / 2);
  arc(w, h, 2.6, 10.3, edge);
  arc(w, h, 0, 10.3, m.dark);
  arc(w, h, 0, 8.16, metal);
  arc(w - 2, h - 2, 0, 1.3, m.high);
  arc(w + 2.79, h + 2.79, 0, 0.64, m.mid);
  c.save();
  c.globalAlpha *= unfurl;
  arc(w + 13, h + 17, 0, 1.8, edge);
  arc(w + 14, h + 18, 0, 0.8, m.light);
  for (let i = 1; i < 18; i++) {
    const theta = start + (i * tau) / 36,
      x = (w + 13) * cos(theta),
      y = (h + 17) * sin(theta);
    if (i % 3 === 0) {
      star(c, x, y, i === 9 ? 10 : 6, m.deep, a);
      star(c, x, y, i === 9 ? 7 : 4, m.light, a);
    } else disk(c, x, y, 1.35, m.mid);
  }
  c.restore();
  if (front) {
    star(c, -w - 10, 0, 19, m.dark, -a);
    star(c, -w - 10, 0, 16, m.gold, -a);
    star(c, -w - 10, 0, 11, m.high, -a);
    disk(c, -w - 10, 0, 2.4, m.deep);
    disk(c, w, 0, 6.2, m.deep);
    disk(c, w - 1, -1, 4.7, m.light);
  }
  if (sin(angle) >= 0 === front) {
    const x = w * cos(angle),
      y = h * sin(angle),
      r = 11.2 + 2.8 * sin(angle);
    jewel(c, x, y, r, m);
    shine(c, x - 4, y - 5, 24 * pulse(t, 2.95, 3.52, 4.17), mist);
  }
  c.restore();
}
function flourish(c: Ctx, t: number, m: Alloy) {
  const p = phase(t, 2.75, 4.06);
  if (p < 0.002) return;
  c.save();
  c.translate(800, 768);
  c.globalAlpha = 0.87 * p;
  for (const sign of [-1, 1]) {
    c.save();
    c.scale(sign, 1);
    const fade = stops(c.createLinearGradient(18, 0, 150 * p + 18, 0), [
      m.mid,
      m.gold,
      m.light + "00",
    ]);
    ray(c, 19, 0, 18 + p * 150, 0, fade, 1.35);
    disk(c, 15, 0, 1.84, m.mid);
    c.restore();
  }
  star(c, 0, 0, 10, m.mid);
  star(c, 0, 0, 6, m.high);
  c.restore();
}
export function instrument(c: Ctx, t: number, mist: boolean) {
  const m = mist ? steel : brass;
  const settled = phase(t, 0.62, 3.51);
  const y = 452 - 51 * phase(t, 0.3, 3.7);
  const grow = 1.43 - 0.43 * phase(t, 0.065, 3.17);
  if (t <= 0.01) return;
  c.save();
  c.translate(800, y);
  c.scale(grow, grow);
  c.globalAlpha = phase(t, 0.06, 0.49);
  equator(c, m, t, mist, false);
  const top = mechanism(c, m, t);
  equator(c, m, t, mist, true);
  const theta = -1.3 * phase(t, 1.32, 3.92, linear);
  shine(
    c,
    156 * cos(theta),
    159 * sin(theta),
    21 * pulse(t, 1.64, 2.13, 2.61),
    mist,
  );
  shine(c, top.x - 2, top.y - 3, 38 * pulse(t, 2.42, 2.9, 3.52), mist);
  c.restore();
  halo(c, 800, 611, 149, mist ? "#244f7a" : "#824a1a", settled * 0.12, 0.077);
  flourish(c, t, m);
}

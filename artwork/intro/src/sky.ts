import {
  Ctx,
  tau,
  sin,
  cos,
  noise,
  phase,
  soft,
  stops,
  halo,
  oval,
  ray,
  disk,
  star,
  shine,
  line,
} from "./lens";

function atlas(c: Ctx, t: number, mist: boolean) {
  const zoom = phase(t, 0.15, 3.98),
    fade = phase(t, 1.15, 4.2, soft);
  const ink = mist ? "#355f92" : "#a46324",
    pale = mist ? "#94bce2" : "#e6bf78";
  halo(c, 783, 461, 648, mist ? "#84bcec" : "#e7c288", 0.4 - 0.12 * fade, 0.8);
  halo(c, 779, 394, 471, mist ? "#f9fdff" : "#fffefa", 0.98);
  halo(c, 695, 225, 517, "#ffffff", 0.59, 0.48);
  c.save();
  c.translate(800, 452 - 52 * phase(t, 0.3, 3.7));
  c.scale(1.27 - zoom * 0.27, 1.27 - zoom * 0.27);
  c.globalAlpha = 0.19 - 0.09 * fade;
  c.rotate(-0.38 + 0.49 * zoom);
  // Two engraved circles and a continuously graduated limb.
  for (const r of [275, 281, 330, 436, 453, 625])
    oval(c, 0, 0, r, r, ink, r === 436 ? 1.4 : 0.77);
  c.beginPath();
  for (let i = 0; i < 240; i++) {
    const a = (i * tau) / 240,
      u = cos(a),
      v = sin(a),
      r = i % 20 === 0 ? 414 : i % 5 === 0 ? 424 : 430;
    c.moveTo(u * r, v * r);
    c.lineTo(436 * u, 436 * v);
  }
  line(c, ink, 1.05);
  for (let i = 0; i < 12; i++) {
    const a = (i * tau) / 12,
      u = cos(a),
      v = sin(a);
    ray(c, u * 270, v * 270, u * 455, v * 455, pale, 1);
    star(c, u * 444, v * 444, i % 3 ? 6 : 11, ink, a, 1);
  }
  c.rotate(-0.12 + zoom * 0.25);
  for (const a of [-0.56, 0.56]) {
    const x = cos(a),
      y = sin(a);
    oval(c, 0, 0, 698, 201, ink, 1, a);
    oval(c, 0, 0, 697, 190, pale, 0.9, a);
    const angle = (a < 0 ? 1 : -1) * (0.4 + 1.8 * zoom);
    const sx = 698 * cos(angle),
      sy = 201 * sin(angle);
    disk(c, x * sx - y * sy, x * sy + y * sx, 5, ink);
  }
  c.restore();
  // A pair of star charts. Projected positions have a small parallax shift.
  const patterns = [
    [
      [180, 403],
      [254, 301],
      [346, 314],
      [408, 251],
      [507, 231],
      [548, 144],
    ],
    [
      [233, 522],
      [314, 608],
      [412, 593],
      [446, 680],
    ],
    [
      [1098, 267],
      [1126, 191],
      [1214, 286],
      [1283, 279],
      [1324, 367],
      [1431, 396],
    ],
    [
      [1133, 594],
      [1230, 571],
      [1317, 632],
      [1347, 524],
      [1428, 489],
    ],
  ];
  c.save();
  c.translate(800, 430);
  c.scale(1.076 - 0.076 * zoom, 1.076 - 0.076 * zoom);
  c.translate(-800, -430);
  patterns.forEach((points, k) => {
    points.forEach(([x, y], i) => {
      const vis = phase(t, 0.04 * i + 0.06 * k, 0.8 + 0.04 * i + 0.06 * k);
      const weight = 0.52 + 0.23 * sin(t * 2 + i * 4 + k);
      if (i) {
        const [px, py] = points[i - 1];
        c.globalAlpha = 0.27 * vis;
        ray(c, px, py, x, y, mist ? "#457fac" : "#b9884e", 1.06);
      }
      c.globalAlpha = vis * weight;
      disk(c, x, y, 2.35, mist ? "#3978b7" : "#ae7025");
      if ((k + i) % 3 === 0) {
        star(c, x, y, 10 * weight + 4, mist ? "#407fba" : "#bd7b29", 0.04);
        disk(c, x, y, 1.8, "white");
      }
    });
  });
  c.restore();
  const orbit = phase(t, -0.08, 1.62, soft),
    a = -1.99 + orbit * tau;
  c.save();
  c.translate(800, 452 - 52 * phase(t, 0.3, 3.7));
  c.rotate(-0.48 + 0.29 * zoom);
  const r = 379 - 191 * phase(t, 0.2, 1.94),
    h = r * (0.56 + 0.38 * zoom);
  c.globalAlpha = 1 - phase(t, 1.02, 1.88);
  const sweep = stops(c.createLinearGradient(-r, 0, r, 0), [
    mist ? "#569fd666" : "#d8993466",
    mist ? "#4296cf" : "#d99a36",
    mist ? "#d5fcff" : "#fff5ce",
    mist ? "#2568ad" : "#b76c14",
  ]);
  for (let i = 0; i < 3; i++)
    oval(c, 0, 0, r + i * 7, h + i * 7, sweep, i === 0 ? 3 : 0.92, 0, -1.99, a);
  const x = r * cos(a),
    y = h * sin(a);
  disk(c, x, y, 7, mist ? "#237dc5" : "#dd8920");
  shine(c, x, y, 29 + 12 * sin(t * 6), mist);
  c.restore();
}
export function sky(c: Ctx, t: number, mist: boolean) {
  c.fillStyle = mist ? "#eaf2fa" : "#f7f5f0";
  c.fillRect(0, 0, 1600, 1024);
  atlas(c, t, mist);
  c.save();
  for (let i = 0; i < 157; i++) {
    const phase0 = noise(i + 83) * tau,
      x = 95 + 1409 * noise(i * 33 + 57) + 18 * sin(t * 0.32 + phase0);
    const y = 110 + noise(i * 11) * 730 - 53 * t * (0.15 + noise(i)) * 0.6;
    const amp = 0.5 + 0.49 * sin(phase0 + 2 * t),
      r = (0.6 + noise(i + 145) * 1.9) * (0.72 + amp * 0.4);
    c.globalAlpha = (0.18 + amp * 0.48) * (1 - 0.56 * phase(t, 2.4, 4.7));
    const ink = i % 2 ? (mist ? "#5a99cd" : "#e0af55") : "white";
    if (i % 11 === 0) star(c, x, y, r * 3.6, ink, 0.24);
    else disk(c, x, y, r, ink);
  }
  c.restore();
  const base = mist ? "#eaf2fa" : "#f7f5f0";
  // Leave the lettering in still air as the constellations settle.
  c.save();
  c.globalAlpha = phase(t, 2.18, 2.91, soft) * 0.93;
  c.translate(800, 694);
  c.scale(1, 0.238);
  const clearSpace = c.createRadialGradient(0, 0, 0, 0, 0, 495);
  clearSpace.addColorStop(0, base);
  clearSpace.addColorStop(0.56, base);
  clearSpace.addColorStop(1, base + "00");
  c.fillStyle = clearSpace;
  c.fillRect(-495, -495, 990, 990);
  c.restore();
  const veil = stops(c.createLinearGradient(0, 0, 1600, 0), [
    base,
    base + "00",
    base + "00",
    base + "00",
    base + "00",
    base + "00",
    base + "00",
    base + "00",
    base,
  ]);
  c.fillStyle = veil;
  c.fillRect(0, 0, 1600, 1024);
  c.fillStyle = stops(c.createLinearGradient(0, 0, 0, 1024), [
    base,
    base + "00",
    base + "00",
    base + "00",
    base + "00",
    base + "00",
    base + "44",
    base,
    base,
  ]);
  c.fillRect(0, 0, 1600, 1024);
}

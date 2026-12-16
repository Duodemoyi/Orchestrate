import { Easing, interpolate } from "remotion";

export type Ctx = CanvasRenderingContext2D;
export type Paint = string | CanvasGradient;
export const tau = Math.PI * 2;
export const { cos, sin, abs, sqrt, pow } = Math;
export const linear = Easing.linear,
  glide = Easing.bezier(0.27, 0.02, 0.17, 1),
  ease = Easing.bezier(0.4, 0, 0.22, 1),
  soft = Easing.bezier(0.38, 0, 0.62, 1);
export function phase(t: number, a: number, b: number, easing = glide) {
  return interpolate(t, [a, b], [0, 1], {
    easing,
    extrapolateLeft: "clamp",
    extrapolateRight: "clamp",
  });
}
export const pulse = (t: number, a: number, b: number, c: number) =>
  phase(t, a, b, soft) * (1 - phase(t, b, c, soft));
export const noise = (i: number) => {
  const f = sin(i * 133.13 + 4.31) * 53266.77;
  return f - Math.floor(f);
};
export function stops(g: CanvasGradient, colors: string[]) {
  colors.forEach((c, i) => g.addColorStop(i / (colors.length - 1), c));
  return g;
}
export function fill(c: Ctx, paint: Paint) {
  c.fillStyle = paint;
  c.fill();
}
export function line(c: Ctx, ink: Paint, w: number) {
  c.strokeStyle = ink;
  c.lineWidth = w;
  c.stroke();
}
export function disk(c: Ctx, x: number, y: number, r: number, ink: Paint) {
  c.beginPath();
  c.arc(x, y, r, 0, tau);
  fill(c, ink);
}
export function oval(
  c: Ctx,
  x: number,
  y: number,
  w: number,
  h: number,
  ink: Paint,
  weight: number,
  rot = 0,
  from = 0,
  to = tau,
) {
  c.beginPath();
  c.ellipse(x, y, w, h, rot, from, to);
  line(c, ink, weight);
}
export function ray(
  c: Ctx,
  x1: number,
  y1: number,
  x2: number,
  y2: number,
  ink: Paint,
  w: number,
) {
  c.beginPath();
  c.moveTo(x1, y1);
  c.lineTo(x2, y2);
  line(c, ink, w);
}
export function poly(
  c: Ctx,
  points: number[],
  ink: Paint,
  stroke?: Paint,
  width = 1,
) {
  c.beginPath();
  c.moveTo(points[0], points[1]);
  for (let i = 2; i < points.length; i += 2) c.lineTo(points[i], points[i + 1]);
  c.closePath();
  fill(c, ink);
  if (stroke) line(c, stroke, width);
}
export function halo(
  c: Ctx,
  x: number,
  y: number,
  r: number,
  col: string,
  opacity: number,
  aspect = 1,
) {
  if (opacity <= 0.001 || r < 0.01) return;
  c.save();
  c.globalAlpha *= opacity;
  c.translate(x, y);
  c.scale(1, aspect);
  const g = c.createRadialGradient(0, 0, 0, 0, 0, r);
  g.addColorStop(0, col);
  g.addColorStop(0.32, col + "90");
  g.addColorStop(1, col + "00");
  c.fillStyle = g;
  c.fillRect(-r, -r, 2 * r, 2 * r);
  c.restore();
}
export function star(
  c: Ctx,
  x: number,
  y: number,
  r: number,
  ink: Paint,
  a = 0,
  aspect = 0.74,
) {
  if (r < 0.03) return;
  c.save();
  c.translate(x, y);
  c.rotate(a);
  c.scale(aspect, 1);
  c.beginPath();
  c.moveTo(0, -r);
  for (let i = 0; i < 4; i++) {
    c.bezierCurveTo(0.065 * r, -0.19 * r, 0.19 * r, -0.065 * r, r, 0);
    c.rotate(tau / 4);
  }
  fill(c, ink);
  c.restore();
}
export function shine(c: Ctx, x: number, y: number, r: number, mist: boolean) {
  if (r <= 0.3) return;
  halo(c, x, y, r * 1.6, mist ? "#6bceff" : "#ffbb40", 0.55);
  halo(c, x, y, r * 0.8, "#ffffff", 1);
  halo(c, x, y, r * 3, "#ffffff", 0.88, 0.026);
  star(c, x, y, r, "white", 0.16);
  star(c, x, y, r * 0.5, "#ffffffdf", 0.96, 1);
}
export const brass = {
  dark: "#573017",
  deep: "#794018",
  mid: "#b77731",
  gold: "#df9c48",
  light: "#f8d58e",
  high: "#fff6ce",
  hot: "#fffef5",
  accent: "#915e37",
  face: "#fff2cf",
};
export const steel = {
  dark: "#1b395d",
  deep: "#284f7b",
  mid: "#5a80a7",
  gold: "#88b4d2",
  light: "#c9e1f5",
  high: "#effbff",
  hot: "#ffffff",
  accent: "#406d9c",
  face: "#daeffe",
};
export type Alloy = typeof brass;
export function jewel(c: Ctx, x: number, y: number, r: number, m: Alloy) {
  if (r < 0.08) return;
  c.save();
  c.translate(x, y);
  disk(c, 0, 0, r * 1.24, m.dark);
  disk(
    c,
    0,
    -0.03 * r,
    r * 1.17,
    stops(c.createLinearGradient(-r * 0.66, -r, r * 0.48, r), [
      m.light,
      m.high,
      m.mid,
      m.deep,
      m.light,
    ]),
  );
  disk(c, 0, 0, r * 0.97, m.dark);
  disk(
    c,
    0,
    0,
    r * 0.89,
    stops(c.createRadialGradient(-r * 0.34, -r * 0.48, 0.02 * r, 0, 0, r), [
      "#ecffff",
      "#60bfea",
      "#2c7fb8",
      "#174773",
      "#0f2d51",
    ]),
  );
  c.beginPath();
  c.arc(0, 0, r * 0.71, 0.17, 1.91);
  line(c, "#94dfff", 0.09 * r);
  disk(c, -r * 0.3, -r * 0.43, r * 0.19, "#ffffff");
  disk(c, r * 0.34, r * 0.32, r * 0.076, "#c6faff");
  c.restore();
}

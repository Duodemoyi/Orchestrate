import { instrument } from "./astrolabe";
import { useLayoutEffect, useRef } from "react";
import {
  AbsoluteFill,
  Easing,
  Interactive,
  interpolate,
  useCurrentFrame,
  getRemotionEnvironment,
  useVideoConfig,
} from "remotion";
import { sky } from "./sky";
import type { Ctx } from "./lens";

type Props = { mist: boolean };
// Four seconds including a quiet hold. The instrument settles before the
// clock stops so the native player can fade from any of the final frames.
const cue = (seconds: number) => 0.045 + seconds * 1.125;

function Plate({
  paint,
  mist,
}: {
  paint: (c: Ctx, t: number, mist: boolean) => void;
  mist: boolean;
}) {
  const ref = useRef<HTMLCanvasElement>(null);
  const sample = useRef<HTMLCanvasElement | null>(null);
  const frame = useCurrentFrame();
  const { fps } = useVideoConfig();
  const width = 1600,
    height = 1024;
  useLayoutEffect(() => {
    const c = ref.current!.getContext("2d")!;
    c.clearRect(0, 0, width, height);
    const time = cue(frame / fps);
    if (paint !== instrument || !getRemotionEnvironment().isRendering) {
      c.save();
      paint(c, time, mist);
      c.restore();
      return;
    }
    // Supersample the etched metal in space and across a short shutter
    // interval. Composite in premultiplied alpha before video encoding.
    if (!sample.current) {
      sample.current = document.createElement("canvas");
      sample.current.width = width * 2;
      sample.current.height = height * 2;
    }
    const ctx = sample.current.getContext("2d")!;
    const count = time < 3.5 ? 3 : 1;
    c.save();
    c.globalCompositeOperation = "lighter";
    c.globalAlpha = 1 / count;
    c.imageSmoothingQuality = "high";
    for (let i = 0; i < count; ++i) {
      const offset = ((i + 0.5) / count - 0.5) * 0.48;
      ctx.save();
      ctx.scale(2, 2);
      ctx.clearRect(0, 0, width, height);
      paint(ctx, cue((frame + offset) / fps), mist);
      ctx.restore();
      c.drawImage(sample.current, 0, 0, width, height);
    }
    c.restore();
  }, [frame, fps, height, width, mist, paint]);
  return (
    <canvas
      width={width}
      height={height}
      ref={ref}
      style={{ display: "block" }}
    />
  );
}
function Signature({ mist }: Props) {
  const frame = useCurrentFrame();
  const { fps } = useVideoConfig();
  return (
    <Interactive.Div
      name="Orchestrate"
      style={{
        position: "absolute",
        top: 634,
        left: 150,
        width: 1300,
        height: 119,
        fontFamily: '"Baskerville Old Face", Garamond, Georgia, serif',
        fontWeight: 400,
        fontSize: 94,
        textAlign: "center",
        lineHeight: 1.21,
        color: mist ? "#28496c" : "#623d28",
        letterSpacing: interpolate(frame, [1.93 * fps, 3.42 * fps], [8, 3.6], {
          extrapolateLeft: "clamp",
          extrapolateRight: "clamp",
          easing: Easing.bezier(0.22, 0.05, 0.2, 1),
        }),
        opacity: interpolate(frame, [1.89 * fps, 2.95 * fps], [0, 1], {
          extrapolateLeft: "clamp",
          extrapolateRight: "clamp",
          easing: Easing.bezier(0.38, 0, 0.28, 1),
        }),
        translate:
          "0px " +
          interpolate(frame, [1.88 * fps, 3.16 * fps], [20, 0], {
            extrapolateLeft: "clamp",
            extrapolateRight: "clamp",
            easing: Easing.bezier(0.26, 0, 0.18, 1),
          }) +
          "px",
      }}
    >
      Orchestrate
    </Interactive.Div>
  );
}
function Intro({ mist }: Props) {
  return (
    <AbsoluteFill style={{ backgroundColor: mist ? "#eaf2fa" : "#f7f5f0" }}>
      <Interactive.Div
        name="星图与轨迹"
        style={{ position: "absolute", inset: 0 }}
      >
        <Plate mist={mist} paint={sky} />
      </Interactive.Div>
      <Interactive.Div name="星盘" style={{ position: "absolute", inset: 0 }}>
        <Plate mist={mist} paint={instrument} />
      </Interactive.Div>
      <Signature mist={mist} />
    </AbsoluteFill>
  );
}
export const Paper = () => <Intro mist={false} />;
export const Mist = () => <Intro mist={true} />;

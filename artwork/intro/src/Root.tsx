import { Composition } from "remotion";
import { Paper, Mist } from "./Composition";
export const RemotionRoot = () => (
  <>
    <Composition
      id="Paper"
      component={Paper}
      durationInFrames={240}
      width={1600}
      height={1024}
      fps={60}
    />
    <Composition
      id="Mist"
      component={Mist}
      durationInFrames={240}
      width={1600}
      height={1024}
      fps={60}
    />
  </>
);

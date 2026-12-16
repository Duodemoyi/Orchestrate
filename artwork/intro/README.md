# 内置星盘开场

两款风格共用星轨、表盘和文字的时间轴。`Paper` 使用黄铜色，`Mist` 使用银蓝色。短片为 1600 × 1024、60 帧/秒，共 240 帧。第 0 帧另存为半尺寸 PNG 供解码前显示，第 239 帧以原尺寸保存，供关闭动效或解码失败时使用。

在本目录使用 Node.js 22.13+ 和 npm 安装开发依赖。字标优先使用系统字体 Baskerville Old Face，缺少时外观会有差别。日常 Qt 构建和运行无需 Node.js。

```powershell
npm ci --ignore-scripts
npm run lint
npm run dev
```

确认预览后，在本目录执行以下 PowerShell 命令，替换 [Qt 资源](../../app/resources/intro.qrc)中的六个文件。正式渲染对转动的刻线进行空间和时间采样。

```powershell
foreach ($name in 'Paper', 'Mist') {
    $stem = '../../app/resources/intro/' + $name.ToLowerInvariant()
    npx remotion render src/index.ts $name "$stem.mp4" --codec=h264 --pixel-format=yuv420p --crf=15 --concurrency=4 --x264-preset=medium --muted
    if ($LASTEXITCODE) { throw "渲染 $name 失败" }
    npx remotion still src/index.ts $name "$stem-start.png" --frame=0 --scale=0.5
    if ($LASTEXITCODE) { throw "生成 $name 首帧失败" }
    npx remotion still src/index.ts $name "$stem-still.png" --frame=239
    if ($LASTEXITCODE) { throw "生成 $name 定格图失败" }
}
```

应用负责提醒文字和淡入主页。主要画面和字标需放在第 800 行以上，底部留给提醒。改动后运行 [startup_splash 和 Windows 原生检查](../../app/tests/README.md#原生与可选检查)，核对两套风格、长提醒和关闭动效时的画面。

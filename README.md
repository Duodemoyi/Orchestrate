# Orchestrate

Orchestrate v1.1.0 是一款 Windows x64 便携工作台。最初是为了方便我和同学同时管理几个学习项目。打开主页就能回到最近用过的项目或工具，在项目里直接记笔记，在剪贴板里按标签页保存常用命令、邮箱地址和用户名。

[下载 Windows x64 便携版](https://atomgit.com/Duodemoyi/Orchestrate/releases) · [浏览扩展主题](https://atomgit.com/Duodemoyi/Orchestrate-skins)

下载 `Orchestrate-v1.1.0-windows-x64.zip`，完整解压到可写目录，运行 `Orchestrate.exe`。在「设置 → 风格与布局 → 浏览主题库」中下载并启用主题。点击侧栏底部的星盘可重播开场。

## 功能

| 模块 | 能做什么 |
| --- | --- |
| 主页 | 打开最近访问的项目或工具，写下一句话，下次冷启动时在开场读回。也可点击侧栏底部的应用图标重播开场，单击画面或按 Esc 跳过。 |
| 项目 | 按进行中与已完成归类项目，用文件夹、重点标记和搜索整理协作记录，可绑定本地、WSL 或 SSH 目录。 |
| Git 历史 | 只读查看项目绑定仓库的提交图、分支、标签、文件差异及远端分支对比。 |
| 工具 | 从 JSON 声明接入 Windows、WSL、SSH 工具，使用参数表单和动态下拉。悬停查看命令说明，右键可为单条命令开启结束提醒。内置定时关机。 |
| 剪贴板 | 按标签页和文件夹整理文本、富文本、图片和文件路径；支持快捷剪贴板浮窗与 Windows 本地截图识字。 |
| 设置 | 预览风格与布局，管理扩展主题。主题可定制应用图标、开场动画和整窗背景。可管理动效、皮肤背景、多项全局快捷键、开机启动、托盘和更新。 |

项目协作记录支持 Markdown 即时编辑、[离线公式](docs/math-preview.md)、拖放／粘贴插图（可调尺寸、左／中／右对齐与拖动定位）以及标题／摘要／正文字体着色，可在主窗口与独立窗口之间切换并保留草稿。离线公式支持 `\(A^\top A\)` 等常见矩阵转置写法，但不作为完整 LaTeX 文档编译器。

## 使用与技术文档

- [界面设计约定](DESIGN.md)
- [使用与数据说明](docs/data-and-updates.md)
- [工具接入协议](docs/automation-tool-contract-v1.md) · [可运行样例](docs/examples/tool-adapter/README.md)
- [构建与打包](app/README.md) · [测试说明](app/tests/README.md)
- [架构与边界](docs/architecture.md)
- [开源协议（MIT）](LICENSE)

# Orchestrate

一款常驻托盘的 Windows x64 便携工作台。按 `Alt+X` 唤起窗口，接着写昨天的笔记、查代码改动、跑脚本，或取回一条常用命令。记录保存在程序目录，编辑和公式排版都能离线使用。

[下载 Windows x64 便携版](https://atomgit.com/Duodemoyi/Orchestrate/releases) · [版本历史与升级说明](CHANGELOG.md) · [使用手册](docs/data-and-updates.md) · [扩展主题](https://atomgit.com/Duodemoyi/Orchestrate-skins)

将下载的 ZIP 包完整解压到可写目录，运行 `Orchestrate.exe`。从其他发布渠道迁入前，请先[备份数据](docs/data-and-updates.md#更新与移动)。

> **v1.7.0 更新**　新增私有 GitHub 工具库（仅对仓库授权成员开放，支持设备码持久认证、SHA-256 校验与预览后接入/更新/卸载），并移除随包自带的定时关机与示例工具。数据库仍为 schema 15；升级前请先停用旧版定时关机计划任务，升级后原内置记录自动解锁，已授权成员可从工具库重新下载，未授权用户也可随时通过“手动接入”导入自己的 JSON 工具声明。从更早版本升级前请先[完整备份](docs/data-and-updates.md#完整备份与恢复)。

## 从主页接着做昨天的事

主页左边列出最近打开的 10 个项目，右边列出最近用过的 10 个工具。双击下方的一句话，写下“明天把旋转矩阵的推导整理到笔记里”。下次启动时会先看到它，按 `Esc` 就能跳过开场。点击日历图标还可以切换到“想法”。

| 内置风格 · 暖白 × 陶褐（默认） | 内置风格 · 云白 × 雾蓝 |
| --- | --- |
| [![暖白 × 陶褐风格下的最近项目、最近工具与明日计划](docs/images/home.png)](docs/images/home.png) | [![云白 × 雾蓝风格下的同一个主页](docs/images/home-mist.png)](docs/images/home-mist.png) |

### 第一次打开可以试什么 · v1.2.0

在空白主页点“导入演示笔记”，就能打开一篇带公式、插图和着色的笔记。也可以跳过演示，直接在工具页通过工具库或 JSON 声明接入自己的工具。

| 自选导入内容和快捷功能 | 打开演示笔记，拖动图上的控制点试试 |
| --- | --- |
| [![空白主页中的导入入口和按需开启选项](docs/images/welcome.png)](docs/images/welcome.png) | [![用坐标图展示向量逆时针旋转九十度](docs/images/rotation.png)](docs/images/rotation.png) |

## 把推导、插图和代码放在一起看

建一个“线性代数”项目，用“矩阵与变换”和“向量”两个文件夹整理笔记。点“添加笔记”，给第一页取名后写 Markdown。用“添加记录”跟踪进展，右键文件可切换类型。在末页点右箭头可新建下一页。光标移出公式就能看到[排版结果](docs/math-preview.md)，点回去可以改源码。图片可直接粘贴，也可以拖到另一段。

| 按文件夹整理记录和笔记，给重点内容加星 | 在正文里验证旋转矩阵的正交性 |
| --- | --- |
| [![项目列表和分组整理的线性代数记录](docs/images/projects.png)](docs/images/projects.png) | [![行内公式、矩阵和转置公式的离线排版](docs/images/record.png)](docs/images/record.png) |

### 从 Git 历史找到对应的代码

项目绑定本地、WSL 或 SSH 仓库后，点“Git 历史”查看提交图、分支和标签。双击一条提交就能逐文件查看差异，核对测试里写的 `(-4, 3)` 和笔记里的计算。Git 浏览全程只读。

| 找到验证向量长度的提交 | 查看这次新增的测试代码 |
| --- | --- |
| [![旋转实验的分支合并图和提交列表](docs/images/git-history.png)](docs/images/git-history.png) | [![测试文件中新增的坐标和向量长度校验](docs/images/git-diff.png)](docs/images/git-diff.png) |

## 运行脚本，等完成提醒

点“接入工具”，可在“工具库”登录授权的 GitHub 私有工具库下载、更新和卸载本地工具，或在“手动接入”选取本地、WSL 或 SSH 的 [JSON 声明](docs/automation-tool-contract-v1.md)。两种方式都需先核对完整声明预览再保存。双击命令即可填写参数、运行并查看输出。

[![工具页的状态、命令列表和接入工具入口](docs/images/tools.png)](docs/images/tools.png)

右键命令，勾选“任务结束时提醒”，就可以把窗口收回托盘。后台任务可分别报告“已取消”和“部分成功”。单击提醒正文打开对应工具，点右上角只关闭提醒。

[![平面向量实验生成旋转示意图后显示的成功提醒](docs/images/notification.png)](docs/images/notification.png)

## 收好常用命令，也能从截图取字

在剪贴板新建“常用命令”标签页，把构建、测试、查看工作区状态的命令放在一起。选中条目就能预览全文。可以手动新建，也可以从历史拖入。剪贴板还支持富文本、图片和文件路径。

[![常用命令标签页中的回归测试命令和完整预览](docs/images/clipboard.png)](docs/images/clipboard.png)

快捷剪贴板、截图识字和自动监听默认都关闭，可分别开启。打开快捷键不会自动保存剪贴板历史。

| `Alt+D` 打开快捷剪贴板 | `Alt+S` 框选屏幕文字 |
| --- | --- |
| [![用数字键快速取用三条常用命令](docs/images/quick.png)](docs/images/quick.png) | [![在浮窗中查看已复制的中英文识字结果](docs/images/ocr.png)](docs/images/ocr.png) |
| 按 `Tab` 切换标签页，按回车取用选中项。 | Windows 在本机识别并复制文字。按 `F6` 可切到全文，只复制选中的部分。 |

## 调整主题、托盘和快捷键

点侧栏底部的齿轮，在“风格与布局”切换标准或紧凑布局、预览提醒、浏览主题库。在“运行与托盘”可改快捷键、设置开机启动和关闭窗口后的行为。右图展示全部开启后的效果。

| 风格与布局 | 运行与托盘 |
| --- | --- |
| [![风格预览、主题库、动效与背景开关](docs/images/appearance.png)](docs/images/appearance.png) | [![已启用的开机启动、托盘和三组快捷键](docs/images/shortcuts.png)](docs/images/shortcuts.png) |

### 从主题库安装扩展主题

下图的“曼巴紫 × 冠军金”来自[主题库](https://atomgit.com/Duodemoyi/Orchestrate-skins)。在“设置 → 风格与布局”点击“浏览主题库”，选中主题后下载并启用。下载后可离线使用。

[![启用曼巴紫 × 冠军金扩展主题后的主页](docs/images/purple.png)](docs/images/purple.png)

## 备份数据，查看升级变化 · v1.2.0

保存草稿后，在设置中点“完整备份”，将记录、插图、剪贴板、偏好、主题和本地工具状态保存到一个 `.orbk` 文件。**备份未加密**，请妥善保管。恢复时会先校验并保留旧数据副本。外部项目和原始文件请[另行备份](docs/data-and-updates.md#完整备份与恢复)。

[![设置中的完整备份和从备份恢复按钮](docs/images/backup.png)](docs/images/backup.png)

在“版本与更新”点“版本历史”，离线查看[每版新增功能和升级影响](CHANGELOG.md)。点“检查更新”可获取最新正式版的说明。

[![当前版本号、版本历史和检查更新入口](docs/images/updates.png)](docs/images/updates.png)

部分截图来自作者的 [Orchestrate 开发与使用图解](https://blog.csdn.net/2302_80653507/article/details/172316599)。其余截图使用 v1.2.0 和示例数据。点击图片可查看原图。

## 使用与技术文档

- [界面设计约定](DESIGN.md)
- [使用与数据说明](docs/data-and-updates.md)
- [工具接入协议](docs/automation-tool-contract-v1.md) · [可运行样例](docs/examples/tool-adapter/README.md)
- [构建与打包](app/README.md) · [测试说明](app/tests/README.md)
- [架构与边界](docs/architecture.md)
- [开源协议（MIT）](LICENSE)

感谢 @Zacky3777 贡献工作区的响应式布局。扩展主题独立维护，紫金配色与侧栏插画源自社区贡献（原提案 #4）。

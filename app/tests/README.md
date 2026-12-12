# 测试

生产代码只编译一次，测试与应用链接相同的静态库。用 `ctest --test-dir app/build-qt -N` 查看当前构建的套件。

```powershell
# 日常功能回归；单模块修改可用 -R 选择相关套件。
ctest --test-dir app/build-qt --output-on-failure --no-tests=error

# 打包前完整压力回归。
try {
    $env:ORCHESTRATE_TEST_STRESS = '1'
    ctest --test-dir app/build-qt --output-on-failure --no-tests=error
} finally {
    Remove-Item Env:ORCHESTRATE_TEST_STRESS
}
```

| 范围 | 套件 |
| --- | --- |
| 数据与内置身份 | `builtin_identity`、`database_migration`、`database_schema` |
| 工具接入 | `manifest_parser`、`automation_contract`、`configurable_tools`、`builtin_acceptance`、`adapter_example`、`tool_copy` |
| 文本与内容 | `markdown_edit`、`math_preview`、`git_history`。`clipboard` 覆盖历史、编辑与预览布局。 |
| 主窗口与设置 | `workspace_navigation` 在离屏环境验证导航、草稿、主题库和动效偏好，包括保存失败回滚。`heading_text` 验证编辑、设置控件和托盘入口。 |
| 原生页面动效 | `page_transition_native` 在 Windows 私有桌面验证页面过渡、快速操作和键盘焦点。 |
| 皮肤文件与绘制 | `skin_library` 验证目录、安装、取消和损坏包。`theme_rendering` 检查浅深色下的实际绘制。 |
| Windows 集成 | `autostart`、`global_shortcut`、`startup_visibility`。快捷键占用与回滚在私有桌面验证。 |
| 更新检查 | `release_info` 验证版本与资产，`update_checker` 验证查询和更新界面。 |
| 更新器 | `update_backup`、`portable_update`、`update_tasks`、`update_startup` |
| 定时关机 | `shutdown_process_identity`、`shutdown_result_codes`、`shutdown_task_settings`、`shutdown_disable` |

压力模式保留常规断言，并增加以下操作的重复次数。

| 套件 | 常规 | 压力 | 核对内容 |
| --- | --- | --- | --- |
| `heading_text` | 3 次重建，60 次切页 | 12 次重建，1200 次切页 | 关闭主窗口后控件数量保持稳定 |
| `workspace_navigation` | 8 轮 | 40 轮 | 记录与剪贴板独立窗口、Git 取消和恢复原页 |
| `run_coordinator` | 6 次 | 40 次 | 后台成功与超时交替，每次重复回传后仅收到一次对应通知信号，计时器全部释放 |
| `startup_splash` | 单击、Esc 各 1 次 | 单击、Esc 各 10 次 | 每次冷启动读回提醒，跳过后只进入一次主页，事件不穿透，开场层已销毁 |

## v1.1.0 回归

`command_identity` 检查重复导入、身份冲突、事务回滚和提醒继承。`run_coordinator` 覆盖退出结果、后台归属、超时和通知去重。`home_page` 覆盖最近对象与个人提醒，`startup_splash` 覆盖文字、静态模式、跳过、整窗缩放和隐藏后首次恢复。`startup_visibility` 在 Windows 普通启动及旧更新器隐藏启动下对比开场与主页的原生窗口句柄和四边坐标，并验证主页可见后才确认启动。`verify_package` 对包验收脚本运行独立夹具，实际 ZIP 仍须另跑校验。

`startup_splash` 还验证侧栏重播后页面不变、内置配色联动、扩展图标与开场背景、删除后回退，以及 Windows 快捷方式更新时 EXE 哈希不变、同名用户文件保留。`skin_library` 验证新素材的下载、校验、安装和删除。设置 `ORCHESTRATE_TEST_ARTIFACTS=1` 可留存两款内置风格的主页和开场截图。

WSL 可用时，将 `ORCHESTRATE_TEST_WSL` 设置为已安装的发行版名，核对 `automation_contract` 和 `configurable_tools` 的实测用例结果。完整常规与压力回归分别保留 CTest 日志。真实输入法候选、任务提醒在桌面的实际展示与不同 DPI 的图标需另行实测。

### Windows 原生补测

常规 CTest 中的 `heading_text` 和 `startup_splash` 使用离屏平台。可以在独立 Windows 桌面用同一套测试程序补测标题栏重绘、开场键盘焦点与托盘恢复。请按顺序运行，避免与正在使用相同数据目录的套件并发。

```powershell
./app/build-qt/tests/heading-text-test/HeadingTextTest.exe -platform windows nativeCaptionRepaint
./app/build-qt/tests/heading-text-test/HeadingTextTest.exe -platform windows themedTaskNotifications
./app/build-qt/tests/startup-splash-test/StartupSplashTest.exe -platform windows coordinatorConsumesFirstFrameSkip coldStartKeepsTheHomeFrame hiddenDuringStartupConfirmsHomeOnlyOnRestore emptyRepositoryUsesWelcomeAndTrayRestoreNeverReplays
```

托盘恢复用例触发 Qt 托盘图标的激活信号。系统托盘可用时还会检查关闭窗口后隐藏的路径。检查各套件的 `results.txt` 中是否有 `SKIP`，例如当前 Windows 会话已占用 Alt+D 时，`global_shortcut` 会跳过默认剪贴板快捷键的注册与派发。

## v1.0.1 回归说明

本轮仍在既有 31 个 CTest 套件内增加回归，不新增套件，也不改变测试链接层次。
真实 `AppDatabase` 与 `CollaborationRecordDialog` 的保存、销毁和重开位于 `heading_text`，
没有为提高持久化覆盖而扩大 `markdown_edit` 的链接依赖。

| 套件 | 本轮覆盖 |
| --- | --- |
| `math_preview` | 真实 worker 渲染 `\top`、对照式和跨行矩阵式；混合未知命令时失败项无图像，其他有效公式继续生成图像，原始输入不变。 |
| `markdown_edit` | 即时编辑、公式图像、带分隔符原文复制、失败原文回退，以及金额、转义美元、行内／围栏／缩进代码排除。 |
| `heading_text` | 摘要和正文经真实保存、销毁对话框与数据库连接、重开后逐字符一致，并再次渲染和复制公式原文。 |
| `clipboard` | 预览与编辑正文 20 pt，列表保持标准 11 pt、紧凑 10 pt；覆盖宽窄窗、滚动、新建／编辑／保存／重建及超过 8192 字符单行的既有降级。 |

未修复基线为主线的 `dc1ce3d1722aaa61f4d623d5ffc2ea81de208020`，开发分支为 `fix/v1.0.1-math-clipboard`。
新增回归在基线上按预期暴露旧缺陷：`math_preview` 的对照式断言先通过，随后 `\top` 图像断言失败；
`markdown_edit` 图像数为 1/3；`heading_text` 摘要图像数为 1/2。证据保存在以下构建目录文件中：
`app/build-qt/v1.0.1-top-baseline-math-preview-results.txt`、
`v1.0.1-top-baseline-markdown-edit-results.txt`、`v1.0.1-top-baseline-heading-text-results.txt`，
另有 `v1.0.1-top-baseline-math-preview.log`。

| 修复后验证 | 实际结果 | 日志（均位于 `app/build-qt/`） |
| --- | --- | --- |
| 四项聚焦回归 | 4/4 套件通过，57.56 秒。 | `v1.0.1-focused.log` |
| 完整常规回归 | 31/31 套件通过，158.48 秒。 | `v1.0.1-full-regular.log` |
| 完整压力回归 | 31/31 套件通过，165.82 秒；压力环境变量已清理。 | `v1.0.1-full-stress.log` |

窄窗用例曾因 `QPlainTextDocumentLayout` 的离屏懒布局使 `firstBlock` 的 `lineCount=0` 而失败。
最终保留宽窗实际行数断言，窄窗改用 `WidgetWidth`、水平滚动范围为 0 和纵向滚动范围等稳定行为断言；
没有删去窄窗验证，最终 `clipboard` 通过。

2026-12-11，用户确认真实 Windows 人工验收全部正常，覆盖公式正文与摘要、复制、保存后完全重开、
失败回退，以及剪贴板密度、宽窄窗和编辑往返。入选实拍为外层比赛资料中的
`document/assets/v1.0.1-math-reading.png`；人工证据与上述离屏自动化结果分别记录，不互相替代。

## 隔离与诊断

- 使用专用目录、合成数据库和模拟任务。外部工具接入由 JSON 声明和本地进程夹具验证，不依赖个人工具，不运行业务查询。
- Python 样例使用 CMake 指定的解释器，子进程复用 `sys.executable`；测试不会安装 Python。
- `home_page`、`heading_text`、`workspace_navigation`、`configurable_tools`、`clipboard` 和 `update_checker` 的常规界面截图按需生成。设置 `ORCHESTRATE_TEST_ARTIFACTS=1` 后写入各自构建目录的 `artifacts/`，像素断言始终执行。主页覆盖标准和紧凑布局、灯泡与日历的实际绘制大小、长名称和长句换行。输入法预编辑用例检查占位文字的隐藏和恢复，Windows 选词另用实际应用复核。
- 日志位于 `app/build-qt/Testing/Temporary/` 和各套件的 `results.txt`。
- 可选联网验收使用 `ORCHESTRATE_TEST_LIVE_SKINS=1` 运行 `ThemeRenderingTest atomGitThemes`，从 AtomGit 下载两套主题到临时目录，重新读取后检查配色、图标、开场与素材。发布后用 `ReleaseInfoTest --live-check --expect-tag v1.1.0` 验证正式版接口。
- Windows 动画效果关闭时，`page_transition_native` 会跳过依赖动画的用例。执行记录见构建目录下的 `tests/page-transition-native-test/results.txt`。
- WSL 实机用例通过 `ORCHESTRATE_WSL_TEST_DISTRO` 和 `ORCHESTRATE_TEST_WSL` 选择发行版。原生标题栏检查在 Windows 桌面运行。
- 安装 Windows 中文 OCR 后，设置 `ORCHESTRATE_TEST_WINDOWS_OCR=1` 可让 `clipboard` 从合成桌面框选中英文样图，经系统 OCR 写入离屏剪贴板。

便携包的验收命令见[构建与打包](../README.md#打包与验收)。真实输入法、托盘、多屏和远程认证按相关改动补充检查。

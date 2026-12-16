# 回归检查

[配置构建目录](../README.md#本地构建)后，在仓库根目录运行 [check.ps1](../check.ps1)。脚本使用当前构建缓存里的 CMake 和 CTest，先编译再测试。构建失败、测试失败或未找到用例都会报错。

```powershell
./app/check.ps1
./app/check.ps1 -Filter '^(markdown_edit|math_preview|heading_text)$'
./app/check.ps1 -Mode stress
./app/check.ps1 -Mode all
```

默认执行常规回归，`-Mode all` 顺序运行常规和压力回归。`-BuildDir` 可指定其他已配置目录。构建资源争用时可用 `-Parallel 1`。需要单独运行 CTest 时，在同一工具链环境执行 `ctest --test-dir app/build-qt --output-on-failure --no-tests=error`。压力模式使用 `ORCHESTRATE_TEST_STRESS=1`，检查脚本退出时恢复原值。

## 按改动选择套件

应用与测试共用生产静态库。用 `ctest --test-dir app/build-qt -N` 查看实际注册项。修复尽量先用隔离用例复现，改动公共组件、数据库或构建流程时跑完整回归。发布前检查干净检出能否独立构建。

| 范围 | CTest 套件 | 重点 |
| --- | --- | --- |
| 数据 | `builtin_identity`、`database_migration`、`database_schema` | 旧库优先级、升级前快照、旧字段与身份保留、重开不重复迁移 |
| 完整备份 | `workspace_backup` | 打开中的 WAL 数据库、图片和状态往返、非法路径、损坏与取消、版本不匹配、替换后重开失败回退、从损坏数据库恢复并重启到主页 |
| 声明与配置 | `manifest_parser`、`configurable_tools`、`command_identity`、`adapter_example` | 三类目标、中文与空格路径、动态单选和多选过期、重读失败回滚、匿名命令匹配和提醒继承 |
| 运行和内置工具 | `automation_contract`、`run_coordinator`、`builtin_acceptance`、`tool_copy` | 关闭时取消在途读取，处理控制命令、主动取消、部分成功、超时、错误归属和迟到回传，工具同步不覆盖状态 |
| 编辑器 | `markdown_edit`、`math_preview`、`heading_text` | 公式 `A^\top A` 和未知命令回退、原文复制、图片清理与着色、真实保存后销毁重开、树折叠与无障碍节点映射 |
| 记录分页 | `record_pages` | 零页与命名建页、末页新建、改名与确认删除、最小窗口与长页名、跨页草稿与撤销、写入失败整体回滚、重开 |
| 导航和 Git | `workspace_navigation`、`git_history` | 草稿与撤销、分离收回、主题切换与写入失败、只读差异、分页和取消 |
| 剪贴板 | `clipboard` | 去重和编辑保护、批量回滚、宽窄布局、超长单行、快捷浮窗及 OCR |
| 主页与开场 | `home_page`、`startup_splash`、`startup_visibility` | 空状态可选导入与取消、剪贴板监听默认关闭、演示记录写入失败回退、最近访问、输入法预编辑、GIF 时长与单轮播放、MP4 优先及回退、跳过与重播、旧更新器启动、主窗口位置与句柄保持、可见主页才确认启动 |
| 外观与系统 | `skin_library`、`theme_rendering`、`page_transition_native`、`autostart`、`global_shortcut` | 损坏素材、离线回退、浅深色实际绘制、原生动效、启动项和快捷键冲突 |
| 版本及验包脚本 | `release_info`、`update_checker`、`verify_package`、`release_contract` | 离线版本历史、版本资产、下载地址、哈希和清单错误、启动确认。实际 ZIP 另按[打包与验收](../README.md#打包与验收)检查 |
| 更新器 | `update_backup`、`portable_update`、`update_tasks`、`update_startup` | 备份、目录替换、任务恢复、进程交接和失败回滚 |
| 定时关机 | `shutdown_process_identity`、`shutdown_result_codes`、`shutdown_task_settings`、`shutdown_disable` | 路径与进程归属、停用状态保持及返回码，使用模拟任务 |

压力模式保留常规断言，并增加以下操作的重复次数。

| 套件 | 常规 | 压力 | 核对内容 |
| --- | --- | --- | --- |
| `heading_text` | 3 次重建，60 次切页 | 12 次重建，1200 次切页 | 关闭主窗口后控件数量保持稳定 |
| `workspace_navigation` | 8 轮 | 40 轮 | 记录与剪贴板关闭重开、Git 取消和恢复原页 |
| `run_coordinator` | 6 次 | 40 次 | 后台成功与超时交替，每次重复回传后仅收到一次对应通知信号，计时器全部释放 |
| `startup_splash` | 单击、Esc 各 1 次 | 单击、Esc 各 10 次 | 每次冷启动读回提醒，跳过后只进入一次主页，事件不穿透，开场层已销毁 |

## 隔离与诊断

- `fixtures/splash.mp4` 是自制的 64 × 48、10 fps、无声 H.264 色块，前三帧上红下蓝、后三帧全绿。Windows 用它检查系统解码、画面朝向和播放结束，不需要下载视频或安装第三方播放器。用同一色块序列按 60 fps 生成的 `splash-900.mp4` 和 `splash-901.mp4` 分别验证 15 秒完整播放与超出一帧时拒绝解码。
- 使用临时目录、合成数据库、隔离仓库和模拟任务。工具按 JSON 声明和本地进程夹具验证，避免访问日用数据、执行真实关机或运行个人业务。Python 样例用 CMake 指定的解释器，子进程复用 `sys.executable`。
- 完整检查日志在构建目录的 `ctest-regular.log` 和 `ctest-stress.log`，按名称筛选时使用 `focused-*.log`。诊断还包括 `Testing/Temporary/`、各套件的 `results.txt` 和 `theme-rendering-results.txt`。下一轮可能覆盖同名日志。
- 需要界面截图时设 `ORCHESTRATE_TEST_ARTIFACTS=1`，材料写入套件的 `artifacts/`。保留行为与像素断言。记录实际执行范围、失败和跳过。离屏结果和人工观察分开记录。
- 自动化环境复用同一脚本，固定工具链版本，失败时保存测试日志。不要上传个人数据库、配置和运行目录。

## 原生与可选检查

常规 CTest 中的 `heading_text` 和 `startup_splash` 使用离屏平台。可以在独立 Windows 桌面用同一套测试程序补测标题栏重绘、开场键盘焦点与托盘恢复。请按顺序运行，避免与正在使用相同数据目录的套件并发。

```powershell
./app/build-qt/tests/configurable-tools-test/ConfigurableToolsTest.exe -platform windows multiChoiceRequiresExplicitValidTargets multiChoiceDefaultsAndSnapshotRefresh
./app/build-qt/tests/automation-contract-test/AutomationContractTest.exe -platform windows controlDuringBackgroundDoesNotReplaceRun
./app/build-qt/tests/heading-text-test/HeadingTextTest.exe -platform windows nativeCaptionRepaint
./app/build-qt/tests/record-pages-test/RecordPagesTest.exe -platform windows
./app/build-qt/tests/heading-text-test/HeadingTextTest.exe -platform windows themedTaskNotifications notificationOpensItsOwnTool
./app/build-qt/tests/home-page-test/HomePageTest.exe -platform windows optionalFirstRun backupAndRestoreDialogs
./app/build-qt/tests/startup-splash-test/StartupSplashTest.exe -platform windows singlePassGifKeepsOriginalDelays playerFallbackCancellationAndReuse mp4TakesPriorityAndKeepsTopRowOrientation mp4DurationAndFrameBoundary mediaRespectsMotionSkipAndReminder installedAnimationKeepsColdStartAndReplaySeparate coordinatorConsumesFirstFrameSkip coldStartKeepsTheHomeFrame hiddenDuringStartupConfirmsHomeOnlyOnRestore emptyRepositoryUsesWelcomeAndTrayRestoreNeverReplays
```

托盘恢复用例触发 Qt 托盘图标的激活信号。系统托盘可用时还会检查关闭窗口后隐藏的路径。检查各套件的 `results.txt` 中是否有 `SKIP`，例如当前 Windows 会话已占用 Alt+D 时，`global_shortcut` 会跳过默认剪贴板快捷键的注册与派发。

- **桌面交互**　按改动检查默认及最小窗口、长中文、多屏 DPI、输入法选词、托盘与任务弹窗、修饰键释放后的回贴目标。系统动效关闭时 `page_transition_native` 部分用例会跳过。
- **真实环境**　设置 `ORCHESTRATE_TEST_WSL` 为已安装的发行版名，核对 `automation_contract` 与 `configurable_tools`。安装 Windows 中文 OCR 后用 `ORCHESTRATE_TEST_WINDOWS_OCR=1` 检查合成框选识别。实际 SSH 认证按需单独检查。
- **图片与识字**　`clipboard` 覆盖 schema 11 内联图片迁移、共享引用、损坏文件、完整备份恢复与回退，以及原生组件输入边界和合成文字。识字测试需要 Windows 语言组件。检查 `heading_text` 在窗口显示前保留孤图、显示后完成回收。
- **发布**　`python app/tests/test_release.py` 使用模拟服务验证标签冲突、重复发布、断点续传、摘要错误与下载校验，不读凭据或写远端。`./app/native-check.ps1` 在独立 Windows 桌面串行执行前述原生检查。
- **联网**　可设置 `ORCHESTRATE_TEST_LIVE_SKINS=1` 运行 `ThemeRenderingTest atomGitThemes`。发布后用 `ReleaseInfoTest --live-check --expect-tag <标签>` 验证正式版接口。
- **托盘开销**　在同一隔离环境对比预热后、打开多页、收起及显式关闭页面后的 CPU、私有内存、句柄和子进程。关注持续增长、隐藏后空转和进程残留，短时采样不能代替长期运行。
- **升级与回退**　分别用新装和 schema 10、11、12、13 副本演练。检查迁移至 14、重启读回、快照、图片、工具状态和偏好。模拟新版启动失败和计划任务恢复失败，确认保留恢复材料。手动回退用配套程序和数据整套恢复。

# 构建与打包

产品功能见[首页](../README.md)，实现边界见[架构](../docs/architecture.md)。

## 本地构建

两套星盘短片与首尾帧随源码提供，常规构建直接使用 Qt 资源。改动动画时请参照[开场素材制作说明](../artwork/intro/README.md)。

需要 Qt 6.11.2（Widgets、Sql、Network、Svg、Concurrent、Test）、MinGW 13.1、CMake 3.21+、Ninja、Git、Python 3.11+ 和 Windows PowerShell。客户端本身不依赖 Python；第三方源码已随工程附带，见[依赖说明](third_party/README.md)。

从仓库根目录在 PowerShell 7 中执行。请按安装位置调整路径，确保 CMake 和 Ninja 在 PATH 内。

```powershell
$qt = 'C:/Qt/6.11.2/mingw_64'
$mingw = 'C:/Qt/Tools/mingw1310_64'
$python = 'C:/Python313/python.exe'
$env:PATH = "$qt/bin;$mingw/bin;$env:PATH"
cmake -S app -B app/build-qt -G Ninja -DCMAKE_BUILD_TYPE=Release `
  "-DCMAKE_PREFIX_PATH=$qt" "-DCMAKE_CXX_COMPILER=$mingw/bin/g++.exe" `
  "-DPython3_EXECUTABLE=$python"
if ($LASTEXITCODE -ne 0) { throw 'CMake 配置失败' }
./app/check.ps1
```

默认生成的开发版为 `app/build-qt/orchestrate-dev.exe`，可复用上述 Qt 环境运行，也可执行 `./app/deploy.ps1` 后直接双击。只构建客户端时，在配置命令中加 `-DBUILD_TESTING=OFF`，将最后一行换成 `cmake --build app/build-qt --parallel 3`。测试开关、套件职责及隔离规则见[测试说明](tests/README.md)。

仓库路径含中文时，Qt 的 Windows 工具链可能在配置 CTest 或生成 moc 文件时出错。先在仓库根目录执行 `$sourceDir = (Resolve-Path app).Path`，再创建并进入英文路径的构建目录，例如 `$env:LOCALAPPDATA/Orchestrate/build-qt`。沿用上例的 Ninja、Qt 和编译器参数，将配置命令中的路径改为 `-S $sourceDir -B .`，然后执行 `cmake --build .` 和 `ctest --output-on-failure --no-tests=error`。部署时向 `deploy.ps1` 传入 `-BuildDir` 和这个构建目录的绝对路径。

正式版构建使用 `-DORCHESTRATE_DEV_BUILD=OFF` 生成 `Orchestrate.exe`。在本地验证正式版名称时，可在单独的构建目录使用同一选项。

## 持续集成

AtomGit 的 `.gitcode/workflows/ci.yml` 在推送和合并请求时运行无凭据的发布元数据与协议测试。`windows.yml` 在受信任分支推送或手动触发时使用隔离的 Windows x64 自托管执行机，标签为 `self-hosted`、`windows`、`x64`、`orchestrate`。执行机需配置上述工具链、交互桌面、`QTDIR` 和 `MINGW_ROOT`。请勿在日用电脑上接收不受信任的流水线任务。工作流不需要发布凭据，也不会推送标签。

本地运行 `./app/ci.ps1 -QtRoot $qt -MinGWRoot $mingw -Python $python` 可从仓库根目录配置和运行同一套完整检查。每个 AI 辅助的提交应在末尾注明实际使用的 `Assisted-by` 工具名及 `Signed-off-by: 姓名 <邮箱>`。先核实贡献者信息再签署，签署行需包含提交作者。

## 打包与验收

已配置构建目录后，可从仓库根目录直接使用以下命令。候选验收需要可交互的 Windows 桌面和 Qt 源码许可文件。

```powershell
python app/release.py check v1.6.1
python app/release.py candidate v1.6.1
```

`check` 校验当前提交署名、版本和已存在的本地标签。需要提前试用时可运行 `candidate`。它从干净提交执行一轮完整回归（含压力次数）和原生检查，再打包、核实来源并验收真实 ZIP。产物保存在 `dist/<标签>/<提交前12位>/`。两种模式都不创建标签或发布。

直接发布时只需运行下方的 `publish`，它已包含完整验收。可用 `--archive` 复用同一提交的候选 ZIP。压缩合入会改变提交号，正式版须从合入后的提交重新构建。

正式发布前，在最终提交中将变更记录首行对应的“开发中”换成实际日期（YYYY-MM-DD），同步正式版 README，并将已验收改动合入和推送到 `main`。检查变更记录、署名与贡献出处后，使用 `python app/release.py publish v1.6.1`。该命令需要当前仓库的 Git 写权限以及有发布权限的 AtomGit API 令牌。优先读取进程环境中的 `ATOMGIT_TOKEN` 或 `GITCODE_TOKEN`，也可复用当前 HTTPS 仓库的 Git 凭据管理器。不要将凭据写进文件、命令行参数或日志。

发布命令重新验收，要求本地和远端主分支、已存在的标签、构建记录及包内提交号一致。它仅为通过验收的提交补建标签，按本版 CHANGELOG 建立预发布，上传 ZIP 和校验文件，核对匿名下载后设为最新正式版，最后检查客户端更新接口。网络中断时用同一提交和同一原包重试。已存在的附件、标签或版本说明与候选不符时停止，禁止覆盖已公开的版本。

### 手动复核

1. 更新 `app/CMakeLists.txt` 的应用版本和 [CHANGELOG.md](../CHANGELOG.md)，将最新版本置顶。核对 README、数据库 schema 及升级说明。
2. 运行 `./app/check.ps1 -Mode all`，检查[跳过用例和原生交互](tests/README.md)。提交源码与文档，确认工作树干净。
3. 从仓库根目录运行 [package.ps1](package.ps1)。可用 `QtRoot`、`MinGWRoot`、`CMakeExe`、`NinjaExe` 和 `QtSourceDir` 指定路径。未指定时优先使用 `QTDIR`（Qt）、`app/build-qt/CMakeCache.txt` 和 PATH，Qt 源码默认在 Qt 版本目录下的 `Src`。`QtSourceDir` 提供 Qt Base 和 SVG 的许可与第三方声明。
4. 校验真实 ZIP。下面以 v1.6.1 和 schema 15 为例。发布其他版本时替换两个参数。

```powershell
./app/package.ps1
python app/tests/verify_package.py v1.6.1 15
if ($LASTEXITCODE -ne 0) { throw '便携包验收失败' }
```

脚本从 `git archive HEAD` 构建正式版。默认产物为 `dist/Orchestrate-v1.6.1-windows-x64.zip` 和相邻的 `.zip.sha256`、`.build.json`。包内包含主程序、公式和识字组件、更新器、内置工具、运行库、许可和离线版本历史 `CHANGELOG.md`，以及 `build-info.json` 和 `files.sha256`。候选包使用 `-OutputDir` 指向 `dist/` 下的新目录，校验器用 `--archive` 指定对应 ZIP。不要覆盖同名原件。

验收脚本核对版本、图标、构建来源、完整文件清单和哈希，在无 SDK 环境检查公式、开场、主页可见、正常退出及数据库结构。默认按当前 HEAD 比对来源，复核历史包时用独立构建记录确认 `--source-commit` 的完整值。

打包成功清理本次临时工作目录，失败保留现场，`-KeepWork` 可显式保留。输出路径含非 ASCII 字符时使用系统临时目录编译。确认包验收、相关原生检查和升级回退演练通过后，为已验收提交打标签。发布 ZIP 和校验文件，发布说明取同一版本的变更记录。

# 构建与打包

产品功能见[首页](../README.md)，实现边界见[架构](../docs/architecture.md)。

## 本地构建

需要 Qt 6.11.2（Widgets、Sql、Network、Svg、Concurrent、Test）、MinGW 13.1、CMake 3.21+、Ninja、Python 3.11+ 和 Windows PowerShell。客户端本身不依赖 Python；第三方源码已随工程附带，见[依赖说明](third_party/README.md)。

从项目根目录执行，按本机安装位置调整路径；Python 指向已安装的解释器：

```powershell
$qt = 'C:/Qt/6.11.2/mingw_64'
$mingw = 'C:/Qt/Tools/mingw1310_64'
$python = 'C:/Python313/python.exe'
$env:PATH = "$qt/bin;$mingw/bin;$env:PATH"
cmake -S app -B app/build-qt -G Ninja -DCMAKE_BUILD_TYPE=Release `
  "-DCMAKE_PREFIX_PATH=$qt" "-DCMAKE_CXX_COMPILER=$mingw/bin/g++.exe" `
  "-DPython3_EXECUTABLE=$python"
cmake --build app/build-qt --parallel 3
ctest --test-dir app/build-qt --output-on-failure --no-tests=error
```

默认生成的开发版为 `app/build-qt/orchestrate-dev.exe`，可复用上述 Qt 环境运行，也可执行 `./app/deploy.ps1` 后直接双击。只构建客户端可加 `-DBUILD_TESTING=OFF`。测试开关、套件职责及隔离规则见[测试说明](tests/README.md)。

仓库路径含中文时，Qt 的 Windows 工具链可能在配置 CTest 或生成 moc 文件时出错。先在仓库根目录执行 `$sourceDir = (Resolve-Path app).Path`，再创建并进入英文路径的构建目录，例如 `$env:LOCALAPPDATA/Orchestrate/build-qt`。沿用上例的 Ninja、Qt 和编译器参数，将配置命令中的路径改为 `-S $sourceDir -B .`，然后执行 `cmake --build .` 和 `ctest --output-on-failure --no-tests=error`。部署时向 `deploy.ps1` 传入 `-BuildDir` 和这个构建目录的绝对路径。

正式版构建使用 `-DORCHESTRATE_DEV_BUILD=OFF` 生成 `Orchestrate.exe`。在本地验证正式版名称时，可在单独的构建目录使用同一选项。

## 打包与验收

1. 更新 `app/CMakeLists.txt` 中的应用版本号。
2. 执行[完整压力回归](tests/README.md)，确认构建与测试全部通过。
3. 在项目根目录执行打包与验收脚本（按本机环境传入 `QtRoot`、`MinGWRoot`、`CMakeExe`、`NinjaExe`、`QtSourceDir` 等参数）：

   ```powershell
   ./app/package.ps1
   python app/tests/verify_package.py v1.1.0 11
   ```

打包脚本会重新构建正式版，包含主程序、离线公式组件、更新器、内置工具、Qt 运行库及第三方许可证，并在便携包内生成 `build-info.json` 与逐文件校验清单 `files.sha256`。v1.1.0 默认输出 `dist/Orchestrate-v1.1.0-windows-x64.zip`。候选包可用 `-OutputDir` 指向 `dist/` 下的独立目录，并为校验器指定 `--archive` 和 `--source-commit`。校验器会等待星盘自然结束，确认主页可见，检查 schema 11 和完整文件清单。

打包成功后自动清理本次临时工作目录 `work-*`，失败时保留现场，`-KeepWork` 可显式保留。如果输出路径含非 ASCII 字符，脚本在系统临时目录的 `Orchestrate-packaging/` 中编译，成品仍写入指定的输出目录。此工具链的临时编译路径宜使用英文。`verify_package.py` 核对版本、文件哈希、离线公式、无 SDK 环境的启动退出及数据库结构；当前公式请求包含 3 个应成功公式（含 `A^\top A`）和 1 个未知命令回退检查。

v1.0.1 已从提交 `d6984836aef0ff10a9d89d4a9f15edd48e7fb93a` 生成真实便携包并通过验收：
210 个文件哈希一致，3 个成功公式（含 `A^\top A`）与未知命令回退符合预期，schema 为 10，
移除 SDK 路径后主窗口可见并正常退出。SHA-256 为
`7a265f075b8e5064e9b7aec4fed01bb0f685c3001a6e08e5e170bdf4071f8ecf`。

# 许可与法律声明

本项目源码采用 **AGPL-3.0-or-later**。


本仓库**不包含** Minecraft 游戏文件、Java 运行时或任何 Mojang / Microsoft 版权素材。
下载器只从 Mojang 官方 CDN 或公共镜像获取公开资源文件，
下载到本地的游戏文件、Mojang Java 运行时与第三方库各自适用其原有许可。

---

## Windows 构建（MSVC + C#）

需要 PowerShell 7（`pwsh`）、带 x64 MSVC、CMake 和 Ninja 组件的 Visual Studio Build Tools，以及 .NET 11 SDK。
在仓库根目录运行：

```powershell
# 构建 C++ 核心与 Avalonia 界面（默认 Release）
pwsh -File .\build-win.ps1

# 构建 Debug 并运行核心、离线下载器测试
pwsh -File .\build-win.ps1 -Configuration Debug -Check

# 只构建原生核心，或只构建 C# 界面
pwsh -File .\build-win.ps1 -NativeOnly
pwsh -File .\build-win.ps1 -UiOnly

# 构建并启动界面
pwsh -File .\build-win.ps1 -Run
```

原生部分由 CMake + Ninja 构建，测试由 CTest 驱动；中间文件位于 `build\win\`。
原生可执行文件仍输出到 `build\`，界面输出到 `ui\bin\<Configuration>\net11.0\`。

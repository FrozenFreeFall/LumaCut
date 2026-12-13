# LumaCut 轻剪

LumaCut 是一个面向 Windows x64 的中文视频剪辑器。使用 Qt 6 Widgets、Qt Multimedia、C++17 和 FFmpeg 实现，参考常见桌面剪辑工作流，界面、代码和工程格式独立设计。

![LumaCut-Windows](LumaCut-Windows.png)



## 从素材到成片

1. 启动 `LumaCut.exe`，拖入一个或多个本地视频。素材按顺序加入主轨，双击素材库中的条目可再次追加。也可以把视频路径或单个 `.lcproj` 路径作为启动参数。
2. 在预览上方选择画布和帧率。可选横屏、竖屏、方形和最高 3840 × 2160 的画布，画面等比适配，空白区域以黑色填充。
3. 拖动标尺定位播放头。选中片段后拖两端裁剪，拖片段主体调整顺序。片段太窄时可放大时间线，或在右侧输入原片入点与出点。每个分割片段至少保留 100 毫秒原片。
4. 在右侧调整速度（0.25 到 4 倍）与原声音量（0 到 100%）。输入字幕并按回车，字幕覆盖整段。要只在一段时间内显示字幕，先在开始、结束位置分别分割。
5. 用“保存”写入工程。工程保存相对路径和剪辑参数，不复制原片。迁移时请一并移动素材并保留相对目录结构。非同一盘符的文件可能保留绝对路径。
6. 点击“导出视频”，选择编码器与目标 MP4。默认使用 x264，音频为 48 kHz 双声道 AAC。硬件编码需要相应的 FFmpeg 构建、显卡和驱动，如初始化失败可改回 x264。导出时请给目标磁盘留出临时空间。

| 操作 | 快捷键 |
| --- | --- |
| 新建 / 打开 / 保存 / 另存工程 | Ctrl+N / Ctrl+O / Ctrl+S / Ctrl+Shift+S |
| 导入 / 导出 | Ctrl+I / Ctrl+E |
| 播放或暂停 | 空格 |
| 按导出帧率前后微调 | ← / → |
| 开头 / 结尾 | Home / End |
| 在播放头处切开 | Ctrl+B |
| 复制 / 移除所选片段 | Ctrl+D / Delete |
| 撤销 / 重做 | Ctrl+Z / Ctrl+Y |
| 缩放时间线 | Ctrl + 鼠标滚轮 |

在时间线获得焦点时使用剪辑快捷键。数字和文本输入框有自己的光标与编辑快捷键。

## 在 Windows 上编译

准备 64 位开发环境，所有路径均可替换。源码包不含 SDK 或第三方程序。

- Qt 6.5 或更高版本，安装对应编译器套件及 Qt Multimedia。开发验证使用 Qt 6.8.3 和 MinGW 13.1 x64。
- CMake 3.21 或更高版本、Ninja，确保两个命令位于 PATH。
- Windows 版静态 FFmpeg 和 FFprobe，建议 FFmpeg 7.1。需要 H.264 解码、libx264、AAC、PNG、concat、overlay、atempo 等常见功能。用 `ffmpeg -hide_banner -encoders` 核对编码器。Qt 自带的多媒体 DLL 无法代替这两个命令行工具。

在源码根目录打开 PowerShell。使用 MinGW 时运行

```powershell
.\build-windows.ps1 -QtRoot C:\Qt\6.8.3\mingw_64 -MingwBin C:\Qt\Tools\mingw1310_64\bin -FFmpegBin C:\ffmpeg\bin
```

使用 MSVC 时，在 Visual Studio 的 x64 Developer PowerShell 中选用匹配的 Qt MSVC 套件，并使用独立的构建目录。

```powershell
.\build-windows.ps1 -QtRoot C:\Qt\6.8.3\msvc2022_64 -FFmpegBin C:\ffmpeg\bin -BuildDir build/msvc
```

脚本配置 Release 构建，运行 CTest，再用 windeployqt 部署到 `dist\LumaCut`。双击该目录中的 `LumaCut.exe`。移动程序时请复制整个目录。可用 `-NoDeploy` 仅构建并测试，或用 `-SkipTests` 跳过测试。对外分发前请核对实际使用的 Qt、FFmpeg、编码器和编译器运行库的许可证及随附材料。

也可用 Qt Creator 打开 `CMakeLists.txt`，选择对应的 Desktop Qt 套件并运行 LumaCut 目标。程序依次在可执行文件旁、其下的 `tools` 目录、PATH 查找 ffmpeg 和 ffprobe。

## 实现与测试

| 文件 | 职责 |
| --- | --- |
| `src/Types.*` | 素材与剪辑模型、时间换算、工程校验与原子保存、字幕栅格化 |
| `src/MediaReader.*` | 读取视频信息与缩略图。界面通过最多两个并发任务在后台读取 |
| `src/Editor.*`、`src/Workspace.cpp`、`src/Style.*` | 工程管理、可撤销编辑、中文工作区、图标与样式 |
| `src/Timeline.*` | 缓存片段起点，按可见范围绘制刻度、缩略图与裁剪反馈 |
| `src/Preview.*` | 解码器驱动预览，合并频繁的定位请求，连续同源片段复用解码器 |
| `src/Exporter.*` | 异步运行 FFmpeg，按累积时长对齐输出帧，处理进度、取消和发布 |
| `tests/` | 工程模型、真实音视频导出、预览画面和主窗口编辑流程测试 |

多片段导出逐段生成 H.264 与 PCM 临时 MOV，最终合并时直接复制视频流并统一编码 AAC。该方式限制同时打开的解码器数量，避免把整条时间线拼成一条超长命令。临时文件和成片位于目标盘，成功后才替换目标。单片段直接编码 MP4。取消或失败时保留原有文件。

重新运行测试前，请把 Qt、编译器、ffmpeg 和 ffprobe 的 bin 目录加入当前终端 PATH。执行 `ctest --test-dir build/windows --output-on-failure`。缺少外部媒体工具或 x264 时，相关用例可能显示为 Skipped。预览与编辑器测试使用 Qt 离屏窗口，媒体测试在临时目录生成样片。

## 当前范围

主轨自动合拢，每个片段带原声和一条字幕。时间线使用片头缩略图，音量条显示音量设置。暂未包含独立配乐、多层画中画、转场、关键帧、自动字幕、代理媒体和商业模板。跨文件预览可能因重新加载出现短暂停顿，定位精度受编解码器与源视频帧率影响。高分辨率素材的实时性能取决于硬件和驱动。

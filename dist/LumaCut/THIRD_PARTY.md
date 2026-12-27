# LumaCut 2.1 组件说明

LumaCut 自有源码使用 Apache-2.0，见 LICENSE。第三方组件保留各自许可。

- Qt 6.8.3 动态库及插件，项目地址 https://www.qt.io/ ，源代码 https://download.qt.io/archive/qt/6.8/6.8.3/submodules/ 。开发包使用 Qt 开源版，随附 LGPL-3.0、GPL-3.0 文本。可替换为兼容的动态库。
- FFmpeg 和 FFprobe 是独立命令行工具。此 Windows 构建的工具报告 GPL v3 或更新版本。项目与源码 https://ffmpeg.org/download.html 。Qt Multimedia 另带自己的 FFmpeg 运行库，两者版本可能不同。可在程序目录执行 ffmpeg -version 和 ffmpeg -L 检查具体工具。
- MinGW-w64 及 GCC 运行库，见 licenses 目录中的声明与 GCC Runtime Library Exception。项目 https://www.mingw-w64.org/ 和 https://gcc.gnu.org/ 。
- 可选的 whisper.cpp 和 Whisper tiny 模型使用独立许可。包含离线识别时，许可文件在 whisper 子目录，项目 https://github.com/ggml-org/whisper.cpp 和 https://github.com/openai/whisper 。

本地构建清单仅描述当前开发包。公开分发前应核对实际部署的二进制版本、对应源代码、构建配置与各组件的再分发材料。

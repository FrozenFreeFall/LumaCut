# LumaCut CLI 使用手册

LumaCut-CLI.exe 是 Windows 控制台程序。它直接读写桌面版能打开的 `.lcproj`，使用同一套时间线、字幕和渲染代码。AI 可以通过命令行或 JSON 管道调用。程序在本机运行，剪辑时无需启动桌面窗口。执行器接受结构化操作，自然语言由调用它的 AI 转成命令。

## 三分钟跑通

解压时保留完整程序目录，里面包含 Qt、FFmpeg、ffprobe、语音模型和示例。以下命令在该目录打开的 PowerShell 中运行，第一行取得程序目录，之后会在临时目录下新建一个独立工作区。

```powershell
$install = (Get-Location).Path
$cli = Join-Path $install "LumaCut-CLI.exe"
$task = Join-Path $install "examples\title-card.json"
$workspace = Join-Path $env:TEMP ("LumaCut-" + [guid]::NewGuid().ToString("N"))
New-Item -ItemType Directory -Path $workspace | Out-Null
Set-Location -LiteralPath $workspace
[Console]::OutputEncoding = [System.Text.UTF8Encoding]::new($false)
& $cli capabilities
& $cli validate --file $task
if ($LASTEXITCODE -eq 0) { & $cli run --file $task --job intro }
& $cli inspect --scope summary
```

示例用图形、文字和关键帧生成 3 秒片头，输出 `title-card.lcproj`、`title-card.png` 和 `title-card.mp4`。用 LumaCut.exe 打开工程即可继续编辑。

| 随附任务 | 输入 | 产出 |
| --- | --- | --- |
| `examples/title-card.json` | 无 | 动画片头、快照、工程 |
| `examples/captions.json` | 当前目录中带声音、至少 4 秒的 `source.mp4` | 两条字幕、SRT、封面、带封面的 MP4、工程 |
| `examples/montage.json` | 同上 | 双镜头转场、调色、音频淡化、关键帧、工程、540p 和 270p 两版 MP4 |

所有相对路径均以**启动 CLI 时的工作目录**解析。任务文件可在别处。输出目录须已存在且可写，同名目标默认报错。重复运行示例时更换工作目录或输出文件名。

## 单条命令和会话

命令可以写作 `clip add` 或 `clip.add`。参数可用 `--trim-start` 或 `--trimStart`，JSON 字段使用 `trimStart`。布尔开关省略值为 true，关闭时明确传 false。字符串可以写成 `--text=--开头的文字`。数组和对象按 JSON 传递，复杂任务建议保存为 UTF-8 文件，避免终端对引号的二次解析。

下面假定 `source.mp4` 至少有 15 秒。示例中的会话互相独立。

```powershell
& $cli project create --session travel --name "海南行" --width 1920 --height 1080 --fps 30
& $cli media import --session travel --file source.mp4 --id m001
& $cli clip add --session travel --media m001 --track V1 --id c001 --start 0
& $cli clip trim --session travel --id c001 --in 2000 --out 15000
& $cli checkpoint --session travel --name rough
& $cli subtitle add --session travel --id s1 --start 0 --end 2000 --text "海南行"
& $cli snapshot --session travel --time 1200 --output travel.png
& $cli project save --session travel --file travel.lcproj
& $cli export --session travel --format mp4 --output travel.mp4 --inspect
```

- 默认会话是 `default`。同一工作目录、同一 `--session` 共享最近一次成功的编辑状态，跨进程可用。多项目并行时给每个项目独立的会话。环境变量 `LUMACUT_CLI_HOME` 可指定会话根目录，默认使用系统的应用本地数据目录。
- 会话自动保存到本地快照。写入桌面工程必须执行 `project.save` 或 `project.saveAs`。工程名用于会话显示，打开磁盘文件时名称取自文件名。工程与备份引用素材路径，移交时要保留相对目录或使用桌面版打包工程。
- `project.open --file travel.lcproj` 记录磁盘版本。工程被其他窗口锁定、删除或改写时拒绝覆盖。`project.saveAs --file travel-v2.lcproj` 切换保存目标，`project.backup --file travel-copy.lcproj` 保持目标不变。`project.restore` 恢复一个独立副本，首次保存须指定新路径。
- `history`、`undo` 和 `redo` 操作当前会话，最多保留 50 次撤销。`checkpoint --name rough` 创建还原点，`rollback --name rough` 恢复编辑内容并保留当前保存路径。它们都不会改写已发布的文件。新建、打开或恢复工程会重置当前会话的历史和还原点。
- 每次普通编辑请求算一次撤销。批任务中的连续编辑合并为一组，显式切换工程和使用历史指令会重新划分历史。只读命令可用于核对当前状态。

## 批量任务

将下面的 JSON 保存为 `task.json`。`project` 为对象时新建工程，为路径字符串时打开已有工程，省略时沿用当前会话。`actions` 按顺序执行，须包含 1 至 10,000 条操作。单个任务或交互行上限为 16 MiB。

```json
{
  "project": {"name":"海边","width":1280,"height":720,"fps":25},
  "actions": [
    {"action":"media.import","id":"sea","file":"source.mp4"},
    {"action":"clip.add","id":"shot","media":"sea","track":"V1","in":500,"out":3500},
    {"action":"clip.color","id":"shot","preset":"warm","saturation":0.95},
    {"action":"subtitle.add","id":"caption","text":"海风正好","start":200,"end":2600},
    {"action":"project.check"},
    {"action":"project.save","file":"sea.lcproj"},
    {"action":"preview","output":"sea-preview.mp4"},
    {"action":"export","output":"sea.mp4","preset":"veryfast"},
    {"action":"quality.check","file":"sea.mp4"}
  ]
}
```

```powershell
& $cli validate --file task.json --session sea
if ($LASTEXITCODE -eq 0) { & $cli run --file task.json --session sea --job final }
```

- `validate --file`、`dry-run --file` 和 `run --file … --dry-run` 都会预演。可对单条操作使用 `--dry-run`。预演会读取素材并校验可确定的参数、引用、锁、范围和路径，跳过正式编码、语音识别及耗时的媒体分析。依赖识别内容的步骤可能返回 `deferred:true`。预演不提交会话和输出，实际执行仍可能遇到磁盘空间、编码器或内容质量问题。
- 传 `--file -` 从标准输入读取整个任务，发送完毕后关闭输入。`interactive`、`run`、`validate`、`dry-run`、`progress`、`cancel` 不能嵌入 `actions`。
- 可以在同一任务中先生成封面再嵌入 MP4，先导出再做质量检查，或连续提交多条 `export` 形成串行导出队列。先前步骤生成的新工程和新素材要等任务成功后再通过 `project.open` 或 `media.import` 加载。
- 输出先写到目标旁的临时目录。全部步骤成功后发布文件并保存会话。普通失败或协作取消会撤销本次未完成的变更。若遇到 `ROLLBACK_FAILED`，须核对提示的文件。强制结束进程、断电以及外部程序同时改写文件都可能中断发布。解码缓存和代理独立于工程，可复用。

## 交互、进度与返回值

`interactive --json` 通过 UTF-8 标准输入、标准输出逐行通信。每行发送一个紧凑 JSON 对象，每条响应立即刷新，关闭输入即结束。空行跳过，错误行不会中止后续命令。调用方应单独读取标准错误流。

```jsonl
{"requestId":"a","session":"cut","action":"project.create","width":640,"height":360}
{"requestId":"b","session":"cut","actions":[{"action":"title.add","text":"出发","end":2500},{"action":"inspect","scope":"summary"}]}
{"requestId":"c","session":"cut","action":"export","job":"first","output":"first.mp4","dryRun":true}
```

每行可用 `requestId`、`session`、`job`、`dryRun`。普通任务文件只放 `project` 和 `actions`，运行选项从命令行传入。单条命令默认也返回 JSON，`--json` 可以省略。成功响应包含 `success`、`action`、`session`、`dryRun`、`data`。批任务的 `data.results` 顺序对应 `actions`，不计入可选的 `project` 初始化。错误示例中 `index` 从零开始。

```json
{"success":false,"action":"run","error":{"index":2,"action":"clip.trim","code":"UNKNOWN_CLIP","message":"找不到片段 shot"}}
```

| 退出码 | 含义 | 调用方处理 |
| --- | --- | --- |
| 0 | 成功或交互进程正常结束 | 交互模式逐行读取 success。检查报告还要读 ok、issues、findings |
| 2 | 请求、引用、依赖或执行失败 | 按 error.code、error.message 和步骤位置修正 |
| 3 | 会话忙碌、工程锁定或磁盘版本冲突 | 等待或检查新版本，保留当前会话，必要时另存 |
| 130 | 已取消 | 核对状态和原会话，确认输出未发布 |

长任务在调用进程中运行，单个交互输入流串行处理。以下两条命令由**另一个进程**在相同工作目录、相同会话执行，任务名对应上面的 `--job final`。未指定名称时使用 `default`。

```powershell
& $cli progress --session sea --job final
& $cli cancel --session sea --job final
```

`progress` 报告 `state`、`percent`、`index`、`total` 和当前操作。状态包括 running、completed、cancelled、failed、interrupted。百分比按操作等权估算。取消命令仅表示请求已送达，以原进程返回和任务终态为准。同名任务复用后，进度记录指向最近一次运行。

## 时间线和素材约定

- 时间使用整数毫秒，区间左闭右开。`clip.add`、`clip.trim` 的 in/out 基于原素材。split、freeze 和 snapshot 的 time 基于时间线。关键帧 time 基于片段起点。`clip.curve` 拆成多段变速，建议执行后重新检查片段。
- `V1` 为磁吸主轨，`V2`、`V3` 可叠加。`T1` 用于字幕，`T2` 默认放标题、形状和调整图层。`A1` 默认接收分离的原声，`A2` 可放旁白，普通音频默认追加到 `A3`。支持最多 64 轨。删除空的自建轨后应重新读取轨道编号。
- `media.scan --folder 素材 --sort recorded --type video` 递归读取拍摄时间，缺失时使用修改时间。取结果的 `ids` 作为 `clip.concat` 的 `media` 数组，配合 `trimStart` 和 `trimEnd` 去掉每段首尾。批内引用素材或片段时推荐显式命名 ID。`media.duplicates` 返回内容一致的组，`media.remove` 只移除未使用的库记录。
- `inspect --scope clips --track V1 --offset 0 --limit 50` 可分页核对片段。`project.check` 会报告缺失素材、字体、LUT、字幕重叠等问题。它是检查操作，返回 `data.ok=false` 仍可能执行成功。需要按报告决定是否导出时，分开执行查询和导出。
- 调整画面常用 `clip.transform`、`clip.color`、`clip.effect`。x/y 是相对画布中心的比例，scale=1 表示原始缩放。局部特效的 polygon 是坐标对数组，tracking 是由原素材毫秒和比例坐标组成的三元组数组。转场设在后一片段开头，交叉转场需要原片余量。
- `clip.audio` 的 volume=1 为原音量，EQ 为 dB，pitch 为半音。duck 开启后 A2 发声时压低该片段。已有关键帧会覆盖对应的静态属性，改成恒定值前先检查关键帧。`keyframe.clear` 会删除整段所有关键帧，需要保留动画时逐帧更新。

## 语音、字幕和交付

`subtitle.recognize --language zh --timed` 使用本地 Whisper，从混音生成 T1 字幕。也可选择 `--file`、`--track` 或 `--clip` 其中一项。默认保护手工字幕。`timed` 请求词元时间，准确度受模型和录音影响。可用 `LUMACUT_WHISPER_CLI` 和 `LUMACUT_WHISPER_MODEL` 指定本地工具与模型。

识别后先检查 `inspect --scope clips --track T1`，用 `subtitle.update` 或 `subtitle.replace` 校对。`subtitle.bilingual --file translation.srt` 按时间重叠匹配用户提供的译文。导入支持 SRT、ASS、SSA、VTT、LRC 和 TXT，导出支持 SRT、ASS、VTT、LRC 和 TXT。

`export` 根据扩展名选格式，支持 mp4、mov、mkv、webm、gif、png 序列目录、mp3、m4a、aac、flac、wav、ogg、opus。单帧图片用 `snapshot`，带排版的封面用 `cover`。视频常用的 `subtitles` 取值有 burn、external、embed、omit，后面三项针对 T1。`profile` 控制输出规格，`preset` 控制编码速度，videoKbps 大于 0 时优先于 crf。硬件支持用 `capabilities --probe` 实测。`quality.check` 检出的黑场、停帧和静音可能是创作选择，请结合画面复核。

## 查阅命令参数

```powershell
& $cli --version
& $cli help
& $cli help clip trim
& $cli schema clip.effect
& $cli capabilities --probe
```

`schema` 的 data 与随附 `schema.json` 相同，使用 JSON Schema 2020-12。单项 schema 给出参数类型、枚举、数值范围和必填项。跨步骤引用、素材时长、轨道锁和与内容有关的限制还需执行预演。`x-mutates` 表示对编辑会话的修改，导出等写文件操作也可能为 false。

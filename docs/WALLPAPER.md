# Atrium 动态壁纸

## 使用

在 Atrium 设置中打开“动态壁纸”，选择本地网页壁纸包的 `project.json`，点击“应用壁纸”。单个自包含的 `.html` 或 `.htm` 文件也可以直接选择。面板按 `general.properties` 中的顺序显示下拉选项、滑块、开关和文本框。调整后再点“应用壁纸”。同一项目在挂起期间提交的参数会在恢复时生效。

本地预览构建的独立面板位于 `dist/WallpaperPreview/动态壁纸设置.lnk`，不需要退出已安装的 Atrium。它只使用同目录的 `Profile/Wallpaper`。关闭设置窗口不会停止壁纸。点击“暂停”会保持静帧，点击“继续播放”会恢复自动控制，点击“关闭壁纸”会清除启用标记并退出壁纸宿主。下次手动启动可使用 `dist/WallpaperPreview/启动壁纸.lnk`。请用普通用户权限启动。

要直接体验鼠标视差，可按 Win+D 露出桌面，在没有图标的位置移动鼠标。桌面图标、右键菜单和框选仍由资源管理器处理。双击按 Windows 的时间和距离设置识别。长按时如果移到图标或其他窗口上，宿主会结束按压，不再补发点击。是否响应点击及长按取决于网页自身，部分网页在 Wallpaper Engine 模式下会关闭浏览器点击按钮。

## 电源与遮挡

| 模式 | 遮挡低于 30% | 遮挡达到 30% 且低于 60% | 遮挡达到 60% |
| --- | --- | --- | --- |
| 接电 · 沉浸互动 | 30 FPS | 20 FPS | 保留静帧并尝试挂起 |
| 电池 · 省电 | 12 FPS | 8 FPS | 保留静帧并尝试挂起 |

帧率为网页 `requestAnimationFrame` 的调度目标，实际帧率取决于内容和硬件。独立于此接口的 CSS 动画、定时器或视频可能有不同的帧率。电源状态未知时采用省电模式。省电模式会静音并停止转发鼠标输入与音频。“壁纸自带声音”控制网页自身的音乐和音效。可选的“跟随系统音乐律动”默认关闭，只在用户主动勾选并应用后，才会在接电播放时分析默认播放设备的声音。所有显示器共用一个 WASAPI 回环流，网页只接收左右声道各 64 段的频谱。程序不使用麦克风，不保存原始音频。音频设备不支持时，壁纸仍可正常播放。

每台显示器独立按工作区与普通窗口矩形的交集计算遮挡面积，重叠部分只计算一次。透明、异形和特殊置顶窗口的可见度为近似值。程序每 750 毫秒采样一次，对跨过 60% 的短暂变化做防抖。完全遮挡、锁屏、屏幕关闭和手动暂停会在检测到时立即发起暂停。

暂停时先停网页动画并静音，从壁纸自身取得一帧，再隐藏 WebView2 并调用 [TrySuspend](https://learn.microsoft.com/en-us/microsoft-edge/webview2/reference/win32/icorewebview2_3#trysuspend)。只在内存中保留 JPEG 压缩帧，重绘或导出预览时临时解码。截帧失败会有限次重试并保留软暂停。

所有屏幕连续保留静帧满 60 秒后，宿主关闭各屏的 [WebView2 控制器](https://learn.microsoft.com/en-us/microsoft-edge/webview2/reference/win32/icorewebview2controller#close) 并释放共享浏览器环境。任何一块屏幕恢复播放都会重置计时。手动暂停、锁屏和关闭屏幕同样适用。此时原生窗口保留静帧，继续检测遮挡和解锁。再次需要播放时会重新加载网页和保存的设置。依赖网页临时变量的音乐进度、互动计数和正在播放的特效可能重置。

## 运行与排查

主程序只在有 `Wallpaper/enabled` 标记时启动独立的 `Atrium.Wallpaper.exe`。主程序正常退出会通知宿主关闭并保留标记。预览版可独立运行，不创建 Windows 开机启动项。宿主需安装 Microsoft Edge WebView2 Runtime。桌面挂载依赖 Explorer 的窗口布局，Windows 版本变化可能影响行为。

下面的命令从源码根目录操作预览构建。

```powershell
$dir = Join-Path $PWD 'dist\WallpaperPreview'
$profile = Join-Path $dir 'Profile'
$hostExe = Join-Path $dir 'Atrium\Atrium.Wallpaper.exe'
$panel = Join-Path $dir 'Atrium\Settings\Atrium.Settings.exe'
$project = Join-Path $PWD 'assets\wallpapers\3847834785\project.json'
& $panel --wallpaper-panel --development --data-dir $profile
& $hostExe --apply $project --mute --data-dir $profile
& $hostExe --status --data-dir $profile
Get-Content -LiteralPath (Join-Path $profile 'Wallpaper\status.json') -Encoding utf8
```

`--apply` 会应用指定的壁纸及参数，`--mute` 可让它静音启动。若要保留面板里保存的所有选项，用 `--resume` 启动即可。

`--pause`、`--resume`、`--stop`、`--shutdown`、`--restore` 和 `--preview` 同样接收 `--data-dir`。`--apply` 还支持 `--music-file <preset.json>` 指定背景歌单配置；`--music-cmd <json>` 可直接控制当前后台音乐（切歌、音量、循环模式、重载歌单库）。`--resume` 可重新启动上次选择的壁纸，`--restore` 只恢复已启用的壁纸。`--preview` 异步导出首屏壁纸画面到 `Wallpaper/preview.jpg`，不截取其他窗口。状态文件里的 `paused` 是暂停请求，`frozen` 表示已保留静帧，`suspended` 表示浏览器确认挂起，`released` 表示控制器已关闭，`snapshotBytes` 是压缩静帧的字节数，`fps` 是目标帧率，`music` 记录当前后台歌单曲目与播放进度。系统回收浏览器子进程可能稍晚于控制器关闭。

### 背景音乐与全局歌单库

- **全局歌单库**：保存在 `Wallpaper/music_library.json`，支持按歌单分组添加本地 `.mp3 / .ogg / .flac / .wav / .m4a / .aac / .opus` 文件或关联文件夹，仅记录路径与元数据，不复制或删除磁盘原文件。
- **每张壁纸专属后台歌单**：保存在各壁纸独立的 `Wallpaper/presets/<hash>.json` 中，可选择“跟随壁纸自带音乐”“此壁纸专属歌单”“使用全局歌单库”或“静音”。启用宿主歌单时会自动静音网页自身音轨，且可选开启“桌面被遮挡时继续后台放歌”（画面仍会在遮挡 60% 并满 60 秒后卸载以省电，仅保留纯音频通道）及在灵动岛联动控制。

宿主拒绝以管理员权限加载网页。不同路径的项目使用不同的虚拟站点，网页本地存储按项目分开。只选择可信且单独存放的壁纸包，网页可访问其目录里的受支持资源。程序限制页面导航、外部资源、下载、弹窗、设备权限及宿主对象访问。资源限制不构成完整的系统级网络隔离。当前不解析 Wallpaper Engine 专用场景包，也不提供独立视频播放器。

## 检查其他应用的内存

在源码根目录运行 `./tools/Measure-AppMemory.ps1` 可查看一次内存快照。`-Interactive` 模式按 R 重新采样，回车退出。`-PassThru` 直接返回含有 `Apps` 列表的对象。工具只读取 Windows 性能计数器，不自动清理内存或关闭应用。

“独占内存”是进程当前独占的物理内存。“已提交”是系统为进程承担的私有内存额度，其中一部分可能驻留在内存里。这两列不能相加。榜单会合并同名进程，并沿仍可识别的父进程链归类部分 WebView2、语言服务和浏览器辅助进程。无法确认归属的进程会分开列出。系统压缩内存单列，内核、共享内存等不计入应用的独占内存列。比较壁纸版本时，请固定项目、分辨率和遮挡状态，并在暂停满一分钟后确认 `released`。

## 构建与测试

原生 CMake 目标 `atrium_core` 会构建宿主，`tools/build.ps1` 将它和主程序放在同一目录。启用 `ATRIUM_BUILD_TESTS` 后可以单独运行以下测试。网页桥接测试需要 Node.js，使用模拟页面和合成事件，不控制桌面鼠标。频谱测试使用合成信号。

```powershell
cmake --preset win-x64 -S native -B native/build/win-x64 -DATRIUM_BUILD_TESTS=ON
cmake --build native/build/win-x64 --config Release --target wallpaper_checks atrium_core
ctest --test-dir native/build/win-x64 -C Release -R '^wallpaper_(checks|bridge)$' --output-on-failure
```

## 示例来源

当前预览使用 [Steam 创意工坊的 4K 星空互动壁纸](https://steamcommunity.com/sharedfiles/filedetails/?id=3847834785)。本地路径为 `assets/wallpapers/3847834785/project.json`。接电时露出桌面，点击角色手中的黄色许愿星 10 次可以触发流星雨。将鼠标移到头部附近可以看到呆毛晃动。面板提供 17 项原包设置，包括倒计时标题和时间。未开放自定义音乐目录和主题色。要隐藏底部音乐控件，可在面板关闭相应开关后点击“应用壁纸”。

另一个本地示例是 [PROJECT ARGON // GEMINI](https://github.com/wanli3300/argon-gemini-wallpaper/tree/37778cfd11b396005f7255e825c309deefefe53b)。原作者为 @高锰酸猫，角色设计为 @ZipZipPipe，适配版署名 wanli3300 与 Gemini 4 Neon。示例按上游 CC BY-NC 4.0 保留原始文件及 LICENSE。壁纸位于本地忽略目录 `assets/wallpapers`，不随 Atrium 发布。

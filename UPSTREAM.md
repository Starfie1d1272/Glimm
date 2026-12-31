# 上游审计与吸收清单

本页是 Glimm 对公开 Lume Desktop 上游的唯一持续审计清单。它记录代码差异和吸收计划；功能已实现、已合并、已在真实 Windows 环境验收须分别标记。每个功能批次的 PR 完成后在相应行补充 PR、验证证据和剩余差异；新上游 revision 发布后续写同一页，不根据用户是否遇到问题决定审计范围。历史来源记录见 [SOURCE-REVISION.txt](SOURCE-REVISION.txt)。

## 2026-12-28：公开 1.2.0 审计

| 项目 | 精确基点 |
|---|---|
| 上游仓库 | [HloongDev/Lumedesktop](https://github.com/HloongDev/Lumedesktop) |
| v1.1.7 tag | `7efc2ef521225414885fe653cd355e028eb0078c` |
| 实际共同祖先 / 完整源码分叉 | [a0435a714804e553391f0d1aa25cfaed06e42820](https://github.com/HloongDev/Lumedesktop/tree/a0435a714804e553391f0d1aa25cfaed06e42820) |
| 上游 main = v1.2.0 | [64fbd6e75cc72e2743634f7e0386c743861858e6](https://github.com/HloongDev/Lumedesktop/tree/64fbd6e75cc72e2743634f7e0386c743861858e6) |
| 上游声明的内部源码 revision | `d02aa8618310de3f9467a43cb52ef2db1c265dec`，仅来源标记，并非可审查的完整 Git 历史 |
| Glimm 审计代码 | `8bee4cf829bf02413c89f1e3f34c64535a8c94d3`（#85 已合入） |

复核命令（两远程均已 fetch）：

```sh
git merge-base origin/main upstream/main
git rev-list a0435a714804e553391f0d1aa25cfaed06e42820..64fbd6e75cc72e2743634f7e0386c743861858e6
git diff --no-renames --name-status a0435a714804e553391f0d1aa25cfaed06e42820 64fbd6e75cc72e2743634f7e0386c743861858e6
```

共同祖先之后公开上游只有一个提交。163 个新增/修改文件（50 A、113 M），另有 5,467 个删除文件。删除主要是 1.2.0 公开模块快照范围变化：宿主、原生材质引擎、账户服务、音乐运行时、网页 UI、安装/打包与资源等。这里完整审计的是**公开差异**；官方安装包的私有实现不能由此推断。禁止直接 merge 该快照或依据删除列表裁剪 Glimm。原有 AGPL、第三方资源许可、来源归属及本分支可独立构建/分发必须保留。

## 2026-12-29：两项单独吸收

- [上游账号测试 UTF-8 修复](https://github.com/HloongDev/Lumedesktop/commit/1883ecf9f3d69cd0bcfb52edbc2312d6b21b1d6f)：仅给 MSVC 的 11 个账号测试目标加 /utf-8；账号库、MinGW 和全局告警策略保持原样。
- [上游 Dock 目标修复源码](https://github.com/HloongDev/Lumedesktop/blob/d2a51ab275ed9b4887150fc7414374c86edcf378/native-rebuild/platform/windows/dock/dock_target_repair.cpp)：只为有唯一注册身份或同产品安装目录版本证据的旧路径补位，不改原 pin 或参数。已知删除的普通快捷方式仅在系统注册身份唯一时恢复；未知、歧义、共享宿主或提权快捷方式不猜测。WindowsApps 继续由 #110 的包名/AUMID 迁移处理；#112/#113 的托盘逻辑未改。
- 验证范围：中文 Windows 的 MSVC 账号测试、隔离桌面的实际 Dock 单击和合成应用矩阵。未安装到日用环境，也未把合成覆盖当成真实 WSLg/PWA 或第三方升级验收。

## 功能吸收批次

以下状态是审计基线，不是发布承诺。**吸收**为已发现独立价值；**融合**需保留 Glimm 现有设计与兼容性；**决策**为用户可感知的产品取舍；**范围**为公开源码或本分支职责限制。只为有意义的功能批次创建 PR/issue，不逐文件开重复 issue。

| 批次 / 涉及模块 | 基线覆盖 / 剩余差异及吸收方向 | 最小实际验收 |
|---|---|---|
| P0 Dock/PWA/app identity | #80 已改善注册身份和重试；融合 Chrome profile + PWA（显式 profile-directory/app-id、Profile.ico 仅作有证据的身份桥接），shared-host/AppsFolder PIDL、Explorer COM 位置仅限文件夹 pin、modal owner；已知删除的 shortcut 唯一身份回退；受限 App Paths/固定或版本化安装路径修复，歧义拒绝。保留 #81 配置、#82 投影。 | Edge/Chrome 不同 profile/PWA 不串组；Arke、Edge 开关只出现一个相应 pin；同名不同应用不合并；卸载/升级不误修。 |
| P0 Dock 点击、Genie / minimize | #83 有按下时快照；融合上游 v3 IPC 原子 HWND/结束 tick 环、GroupSiblingMessage、monitor fallback、consumeClick，hook/renderer/publisher 同步并处理旧 DLL。上游整组窗口同时最小化与原隐藏成员恢复 vs Glimm 当前切换循环需决策；预览成员动态消失、菜单定位、异步 glass lowering/文案单独吸收。 | 快速点击、正在动画时逆向、多个 HWND、多屏/DPI、真实应用退出重开；同一点击只触发一次动作；旧组件版本可安全退化。 |
| P1 Shell、TopStatusBar / menu_bar | #78 已有 Controls/Tray/Input/Clock 与 AppBar；#82 支持 passive fullscreen；#81 canonical preferences、#84 shell ownership/visibility journal 已覆盖部分。融合 V4 allDisplays/applicationMenus/reserve/hideFullscreen/material、wallpaper/widget快捷入口、Win32 HMENU 安全呈现（不复制 foreign owner-draw 指针）、Start menu/任务管理器/用户主动电源动作、显示电量/IME glyph、≤128px 对比度采样、透明命中、弹窗过渡/焦点。复用现有顶栏，不另造 MenuBar。 | 多屏独立 AppBar、全屏进入/退出、应用菜单键鼠、任务栏恢复、空白处/弹窗焦点。 |
| P1 Control Center、任务栏、Desktop Icons | #76 安全 chevron 候选和 #24/#75/#84 的任务栏 ownership/挂起仍保留。融合独立 chevron 开关/取消晚到 popup、以 native geometry 验证可见、无需 reveal 整条任务栏；WinRT radio/hotspot 3秒上界、unknown battery/100% plugged 非充电；TSF 当前 profile 真实枚举和用户显式点击切换（request 不当 success）；status strip 按顶栏 region 去重。fullyHidden preference 和外部 show enforcement/先恢复 input 再解锁，保持原始 native 状态。Cursor 自定义 artwork/size 属新增设置，评估复用现有系统设置入口。 | native tray 打开关闭、Explorer 重启、完全隐藏而独立托盘仍正常、注销恢复、输入法实际语言、电源状态未知/充满、光标缩放/应用。 |
| P1 Launchpad / fullscreen_overlay | 吸收水平/滚轮平滑切页、分页点、idle 1秒回收、共享玻璃与 covered monitor、独立于 foreground 的 opacity 恢复、稀疏区域有界 raster；上游 FullScreenOnly 强制切换属决策，保留 Glimm 紧凑模式选择，#87/#88 需验收。 | 1440p/4K 混合 DPI、来回打开、全屏应用/退出、动画中断、空闲资源回收、现有紧凑模式。 |
| P1 Material / Widget UI | #47 CaptureBackoff、#74 wallpaper atlas 已有部分。#89 玻璃批次须核对。融合按需 WGC lease 与 D3D 解耦、无首帧1.25s/无桌面 fallback 到 wallpaper frost、临时 retry、HWND+PID+graphicsDevice identity、按屏弱共享纹理/有界读取不唤醒 cloud、仅 wallpaper crossfade、lens/scissor 屏缝裁切、Island shoulder/独立 scale、连续 popup tip、Launchpad opaque backdrop；V10/V11 disjoint lens / scale ABI 和可选 Set/FadeWallpaper 需要对齐 host/renderer/本地 engine（公开上游 engine 缺失）。#72 mirror 及 #64 本地前景 glass另有独立审查，不视为本次上游已吸收。 | WGC 禁用/恢复、静态/动态多屏壁纸、本地/云占位图片、旧 DLL、无边界缝、失败后保持事件可用；实际 GPU/内存/视觉比较。 |
| P1 Performance | [#95](https://github.com/Starfie1d1272/Glimm/pull/95) 已提交待审：CPU/memory/network/GPU 按可见消费者需要采样，同进程共享、末消费者退出停止，GPU PDH 释放，缓存不伪造 timestamp，重启采样更新 baseline；桌面样式及 Island 可见/紧凑/展开/预览分别请求实际指标。独立于 #85 media 和玻璃 UI。Windows CI、独审及真实桌面验收待完成。 | 双组件共享；只有 CPU/memory 时无 network/GPU query；全部隐藏/删除后无 collector，恢复时无假峰值，报告真实采样时间。 |
| P2 Wallpaper / decode | WIC JPEG native reduction 后精确缩放，限制超大解码；favorites 公共 catalog 移除是范围差异，保留原功能。 | 大分辨率 JPEG 与 PNG、EXIF orientation、真实像素/内存、正常尺寸不退化。 |
| P2 Calendar / Todo | #86 canonical widget layout 需保留；吸收第九个 Progress theme（日/月/年）、reset appearance 与 reset current theme 区别、弹窗进入退出捕捉/反转并消费重复 pointer、重叠时间段 lane 排布。V7/V8 上游迁移含强制尺寸重置，融合主题不重置用户布局。 | 日/月/年边界与时区，重叠事项、进出弹窗时单击、原主题/大小/位置保存迁移。 |
| P2 Widgets / countdown / spectrum / shared UI | 新增 textColor/style、双轴百分比 exact baseline (100% 即原始尺寸)、DefaultAppearance 保持位置；Spectrum v2 材质保留旧透明行为、Countdown wide style4 header/accent、reference grid。共用 menu presenter/稳定 action ID、灰阶 HSB 保留 hue、D2D/WIC 直接 layered DIB、MotionValue retarget 不多开 timer，避免与 #89 UI 重复。上游 frost 默认、动画默认开启、Spectrum 400×190（Glimm 880×300）、禁用 acrylic/旧 slider 自动 reset 均需决策，保留现有用户偏好。 | 旧设置圆满迁移、100%缩放/多 DPI、重置只改外观、频谱/倒计时切换、灰阶色盘往返、动画重定向。 |
| P2 Organizer / Desktop Icons | 融合同一目录 case-only rename、冲突拒绝而非覆盖；Dock、Organizer descendant path、去重/顺序/原 sync；icon epoch 失效保留旧像素，native/custom menu 分组/完整菜单回退可读。IPC PathToken v6 与 Glimm v5 ExtractMediaThumbnail(#17) 合并规划并同时更新 client+host。 | 重命名文件/目录/仅大小写、被固定或子路径引用、冲突/取消、不丢图标；IPC 新旧安全退化。 |
| P2 Dynamic Island / Clipboard / Radial | #79 已有 privacy 与分项 filter，新增四 bool 组合筛选是否有价值待决策，保留手动清理逻辑；#77 quadrant 有等价支持；#85 media demand 已覆盖，融合 capability flags、playbackRate、0–100% 进度与真实时间区分；radial 同时透明/acrylic 合法组合、未知值拒绝。账户字段在上游缺失属范围。 | 四种剪贴板内容组合/隐私；暂停/倍速/不可 seek；圆形菜单兼容现有合法设置。 |
| Build / deployment / licensing | 上游 CMake 仅构建公开模块、README/BUILDING/CHANGELOG/SOURCE-REVISION/THIRD-PARTY 与 git 配置需评估；吸收新增功能对应源与库依赖，不改为不完整模块构建，不覆盖 Glimm 文档与 origin source。后续更新此页并保存来源。 | Windows 完整构建及实际 installer/portable验证；新 feature linked；旧数据独立导入。 |

## 逐文件可复核账本

以下路径来自上述共同祖先至公开 revision 的无重命名差异，列出全部 163 个 A/M 项。每项同时记录上游变化与审计基点的 Glimm blob 状态：**A** added / **M** modified；**B** 仍是共同祖先 blob（75 项）、**N** 文件不存在（48 项）、**F** 本分支已有不同代码（40 项），上游完全相同 blob 为 0 项。B/N/F 为结构证据，不等于行为缺失/已有覆盖；功能批次表与对应 PR 决定实际吸收状态。Tests 行属于相应功能批次验证参考，避免逐个照搬低价值测试。按目录映射至上表模块；根与 CMake 属构建来源，Windows 根文件属 shell/Launchpad。

- `(root)` (7): `.gitattributes (MB)`, `.gitignore (MB)`, `BUILDING.md (MF)`, `CHANGELOG.md (MB)`, `README.md (MF)`, `SOURCE-REVISION.txt (MB)`, `THIRD-PARTY.md (MF)`
- `native-rebuild` (1): `CMakeLists.txt (MB)`
- `native-rebuild/core/calendar` (6): `calendar_controller.cpp (MB)`, `calendar_controller.h (MB)`, `calendar_preferences_codec.cpp (MB)`, `calendar_settings.h (MB)`, `calendar_types.h (MB)`, `time_progress.h (AN)`
- `native-rebuild/core/desktop_icons` (3): `desktop_icons_policy.cpp (MB)`, `desktop_icons_policy.h (MB)`, `desktop_icons_store.cpp (MB)`
- `native-rebuild/core/dock` (2): `dock_model.cpp (MF)`, `dock_model.h (MF)`
- `native-rebuild/core/dynamic_island` (4): `clipboard_policy.h (AF)`, `island_model.cpp (MB)`, `island_model.h (MB)`, `island_shape.h (MB)`
- `native-rebuild/core/menu_bar` (2): `menu_bar.cpp (AN)`, `menu_bar.h (AN)`
- `native-rebuild/core/minimize_animation` (1): `minimize_animation.h (MB)`
- `native-rebuild/core/organizer` (3): `organizer_model.cpp (MF)`, `organizer_model.h (MF)`, `organizer_store.cpp (MF)`
- `native-rebuild/core/radial` (1): `radial_menu.cpp (MB)`
- `native-rebuild/core/spectrum` (2): `spectrum.cpp (MB)`, `spectrum.h (MB)`
- `native-rebuild/core/taskbar` (3): `taskbar_controller.cpp (MF)`, `taskbar_controller.h (MF)`, `taskbar_state.h (MF)`
- `native-rebuild/core/todo` (3): `todo_json_codec.cpp (MF)`, `todo_model.cpp (MF)`, `todo_types.h (MF)`
- `native-rebuild/core/ui` (1): `motion.h (AN)`
- `native-rebuild/core/wallpaper` (2): `favorites.cpp (MB)`, `favorites.h (MB)`
- `native-rebuild/core/widget` (4): `widget_preferences.cpp (MB)`, `widget_preferences.h (MB)`, `widget_preferences_store.cpp (MB)`, `widget_preferences_store.h (MB)`
- `native-rebuild/platform/windows/calendar` (8): `calendar_renderer.cpp (MB)`, `calendar_renderer.h (MB)`, `calendar_todo_picker.cpp (MB)`, `calendar_todo_picker.h (MB)`, `calendar_todo_ui.cpp (MB)`, `calendar_todo_ui.h (MB)`, `calendar_todo_view.cpp (MB)`, `calendar_todo_view.h (MB)`
- `native-rebuild/platform/windows/control_center` (11): `battery_status.h (AN)`, `control_center_window.h (MF)`, `input_profiles.cpp (AN)`, `input_profiles.h (AN)`, `status_glyph.h (AN)`, `status_strip.cpp (AN)`, `status_strip.h (AN)`, `system_controls.cpp (MF)`, `system_controls.h (MF)`, `tray_chevron.h (AF)`, `tray_geometry.h (AN)`
- `native-rebuild/platform/windows/countdown` (2): `countdown_view.cpp (MB)`, `countdown_view.h (MB)`
- `native-rebuild/platform/windows` (5): `cursor_artwork.h (AN)`, `cursor_size.cpp (AN)`, `cursor_size.h (AN)`, `fullscreen_overlay.h (AN)`, `lume_window_ids.h (MF)`
- `native-rebuild/platform/windows/desktop_icons` (2): `desktop_icons_runtime.cpp (MF)`, `desktop_icons_runtime.h (MB)`
- `native-rebuild/platform/windows/dock` (16): `dock_animation_targets.h (MB)`, `dock_app_identity.cpp (AN)`, `dock_app_identity.h (AN)`, `dock_desktop_layer.cpp (MF)`, `dock_desktop_layer.h (MF)`, `dock_menu_anchor.h (AN)`, `dock_sources.cpp (MF)`, `dock_sources.h (MF)`, `dock_target_repair.cpp (AN)`, `dock_target_repair.h (AN)`, `dock_text.h (AN)`, `dock_window.cpp (MF)`, `dock_window.h (MF)`, `launchpad_reveal.h (AN)`, `launchpad_window.cpp (MF)`, `launchpad_window.h (MB)`
- `native-rebuild/platform/windows/material` (12): `capture_compatibility.h (MF)`, `capture_retry_policy.h (AN)`, `glass-capture.h (MF)`, `glass-scene.h (MF)`, `glass_constants.h (AN)`, `glass_scope.h (MB)`, `lens_clip.h (AN)`, `material_api.h (MB)`, `wallpaper_pixels.h (AN)`, `wallpaper_texture.h (AN)`, `widget_material_runtime.cpp (MB)`, `widget_material_runtime.h (MB)`
- `native-rebuild/platform/windows/material/materials` (3): `frosted-glass.h (MB)`, `liquid-glass-studio.h (MB)`, `liquid-glass.h (MB)`
- `native-rebuild/platform/windows/menu_bar` (11): `menu_bar_actions.h (AN)`, `menu_bar_appearance.h (AN)`, `menu_bar_glyphs.h (AN)`, `menu_bar_motion.h (AN)`, `menu_bar_runtime.cpp (AN)`, `menu_bar_runtime.h (AN)`, `menu_bar_wallpaper.h (AN)`, `native_application_menu.cpp (AN)`, `native_application_menu.h (AN)`, `start_menu.cpp (AN)`, `start_menu.h (AN)`
- `native-rebuild/platform/windows/organizer` (15): `desktop_application_open.cpp (MB)`, `dock_shell_menu.h (MF)`, `item_rename.h (AN)`, `item_rename_dialog.h (AN)`, `organizer_icon_client.cpp (MF)`, `organizer_icon_client.h (MF)`, `organizer_icon_protocol.h (MF)`, `organizer_icons.cpp (MF)`, `organizer_icons.h (MF)`, `organizer_view.cpp (MB)`, `organizer_view.h (MB)`, `shell_menu_appearance.cpp (AN)`, `shell_menu_appearance.h (AN)`, `shell_menu_content.cpp (AN)`, `shell_menu_content.h (AN)`
- `native-rebuild/platform/windows/performance` (6): `performance_demand.h (AN)`, `performance_monitor.cpp (MB)`, `performance_monitor.h (MB)`, `performance_sampler.cpp (MB)`, `performance_sampler.h (MB)`, `performance_view.cpp (MB)`
- `native-rebuild/platform/windows/wallpaper` (2): `static_image.cpp (MB)`, `static_image.h (MB)`
- `native-rebuild/platform/windows/widget_ui` (12): `LumeWidgetColorPicker.cpp (MB)`, `LumeWidgetColorPicker.h (MB)`, `LumeWidgetMenu.cpp (MB)`, `LumeWidgetMenu.h (MB)`, `layered_surface.h (MB)`, `native_widget_window.cpp (MB)`, `native_widget_window.h (MB)`, `reference_grid.h (AN)`, `widget_canvas.cpp (MB)`, `widget_canvas.h (MB)`, `window_composition.h (AN)`, `window_layer_policy.h (MF)`
- `native-rebuild/tests/unit` (13): `calendar_controller_test.cpp (MB)`, `calendar_preferences_store_test.cpp (MB)`, `calendar_settings_test.cpp (MB)`, `desktop_icons_policy_test.cpp (MB)`, `desktop_icons_store_test.cpp (MB)`, `menu_bar_preferences_test.cpp (AN)`, `minimize_animation_test.cpp (MB)`, `organizer_model_test.cpp (MF)`, `performance_metrics_test.cpp (MB)`, `radial_menu_test.cpp (MB)`, `taskbar_controller_test.cpp (MF)`, `todo_test_support.h (MB)`, `widget_preferences_test.cpp (MB)`

## 维护方式

1. 每次上游发布或 main 变化，记录真实公开 revision、上次审计 revision、merge-base、A/M/D 数及公开范围。不得用 tag 名或 release notes 代替 diff。
2. 更新功能批次以区分：已吸收且验证（链接 PR 与真实 Windows 证据）、部分覆盖（明确剩余差异）、计划融合（说明依赖）、产品取舍、范围限制/不采纳（原因）。
3. 避免原样覆盖 Glimm 的已完成身份、配置、投影、点击、shell ownership、按需 media 等实现；新增有价值功能即使与当前故障无关也要进入评估与追踪。
4. 公开快照缺失的实现只基于已有合法公开材料独立实现并验证；不将官方不可见实现宣称为已审计。

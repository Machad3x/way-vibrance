[English](RESEARCH.md) | [Português](RESEARCH.pt.md) | [简体中文](RESEARCH.zh.md)

# 可行性研究 — KWin 6.8 / Wayland（2026-11-05）

奠定 Way Vibrance 架构的技术笔记。参考环境：**CachyOS、Plasma 6.3.1、KWin 6.8.2、Qt 6.12、Wayland 会话**（`qdbus6 org.kde.KWin /KWin supportInformation`）。

> 本项目在 AI（OpenCode）协助下以 vibe coding 方式编写，并由维护者审阅 —— 完整历史见 git 日志。

## 1. 为什么“纯 vibrance-gui”在 Wayland 上不可行

- 在 Windows 上，vibrance-gui 通过驱动 API（NVML/ADL）写入 **CTM（色彩变换矩阵）**，或注册一个管线滤镜。
- 在 Wayland 上，**混成器是 DRM master**；任何用户应用都无法设置 KMS 的 CTM/gamma（这就是 `xrandr --set-output-ctm`、`vibrant-cli` 等不起作用的原因）。混成器之外最多只有 KWin 自身的 ICC/HDR *色彩管理* —— 不适合用于即时的全局增强。
- 结论：正确的位置是**混成器内部**，作为合成的后期处理步骤。KWin 是 KDE 的混成器 → **KWin 特效 API**。

## 2. KWin 6.8 中特效的结构（已对照源码 `KDE/kwin@master` 验证）

### 载入（src/effect/effectloader.cpp / effecthandler.cpp）

- 三个类别：
  1. **编译内置特效**：`kwin_add_builtin_effect(...)` → 链接到二进制文件中；元数据位于 `/usr/share/kwin/builtin-effects/*.json`，含 `"org.kde.kwin.effect": { "internal": true }`。
  2. **脚本特效**（JS/QML，`KWin/Effect` KPackage 类型）：`/usr/share/kwin/effects/<id>/{metadata.json,contents/code/main.js|ui/main.qml}`，用户级则为 `~/.local/share/kwin/effects/<id>/`（KPackage::PackageLoader，`kwin/effects` 服务）。
  3. **第三方 Qt 插件**（我们的情况）：`PluginEffectLoader` 调用 `KPluginMetaData::findPlugins("kwin/effects/plugins")` → 任何带有内嵌元数据、安装在 `<XDG libdir>/kwin/effects/plugins/` 下的 `.so`（在 Arch 上为 `/usr/lib/qt6/plugins/kwin/effects/plugins/` —— 该目录已存在）。
- **KWIN_EFFECT_API_VERSION = 0.237** —— 不承诺二进制兼容；每次 KWin 更新后都要重新编译（整个类别的惯例）。

### 第三方特效：已确认的插件格式

- `metadata.json`：`KPlugin.{Id, Name, Description, Icon, Category: "Appearance", ServiceTypes:["KWin/Effect"], Version, EnabledByDefault:false}`。
- `main.cpp`：`KWIN_EFFECT_FACTORY_SUPPORTED(ClassName, "metadata.json", <supported code>)`（`effect/effect.h` 中的宏；生成 IID 为 `org.kde.kwin.EffectPluginFactory<kwinversion>` 的 `EffectPluginFactory`）
  + `#include "main.moc"`。
- CMake：`find_package(KWin REQUIRED)` → **`KWin::kwin`** 目标（`/usr/lib/cmake/KWin/KWinConfig.cmake`）；安装到 `${KDE_INSTALL_PLUGINDIR}/kwin/effects/plugins`。

### 色彩引擎（核心发现）

- `WindowPaintData::setSaturation/multiplySaturation`（1.0 = 中性；大于 1 的值为**增强**）。在 `src/scene/itemrenderer_opengl.cpp` 中：
  - `if (data.saturation() != 1.0) traits |= ShaderTrait::AdjustSaturation;`
  - `GLShader::FloatUniform::Saturation` uniform **“in linear space”**（源码注释：在线性空间中）应用 —— 色彩上正确，没有额外纹理：使用渲染器现有的窗口合成着色器。
- `requestedEffectChainPosition() == 99` → 最后运行，作用于每个窗口的最终外观。
- `isActive()` 为 false（数值为 1.0 或已禁用）→ 退出特效链：中性时**零开销**。
- 继承的限制：逐窗口处理 → **光标**（硬件平面）不受影响。与 KWin 自带的色盲校正特效有相同的取舍。

### D-Bus

- `org.kde.kwin.Effects`（对象 `/Effects`）：`loadEffect`、`unloadEffect`、`toggleEffect`、`isEffectLoaded`、`isEffectSupported`、`reconfigureEffect`、`activeEffects` —— **在运行中的会话里热载入/热卸载，无需注销**（已在 KWin 6.8.2 上通过内省确认）。*重新编译* .so 后仍需重启会话（插件无法安全地卸载）。
- 特效可以注册**自己的会话服务**（其代码在 `kwin_wayland` 内运行）：我们使用 `org.wayvibrance` + `/Vibrance` 进行实时控制，不触碰 `kwinrc`/`reconfigure`（零闪烁）。
- 工作区的 `windowActivated` 信号：按应用配置的基础（路线图）。

## 2.5 自定义着色器的离屏路径（公开 API，已在 6.8 上验证）

- `OffscreenEffect`（已安装的头文件 `effect/offscreeneffect.h`）是 KWin 自己采用的模式（色盲校正）：对每个窗口执行 `redirect(w)` + `setShader(w, shader)`；**未重定向的窗口会正常转发给 `effects->drawWindow`** —— 也就是说开销可以按状态开关，而基于 uniform 的鲜艳度在普通路径上保持有效。抓取本身使用*中性*的 `WindowPaintData`；饱和度只以 uniform 的形式到达自定义着色器，因此必须由着色器来应用（`saturation.glsl`）。
- `ShaderManager::instance()->generateShaderFromFile(ShaderTrait::MapTexture, QString(), ":/...frag")` → `unique_ptr<GLShader>`；通过 `ShaderBinder` + `setUniform("name", QVector3D/float/…)` 设置具名 uniform。全部为公开 API。
- 插件的 `.frag` 着色器可以 `#include "colormanagement.glsl"`（在 kwin 自己的 qrc 中解析，已链接到进程），并使用 `sourceEncodingToNitsInDestinationColorspace()` / `nitsToDestinationEncoding()` —— RGB 增益在线性空间中应用，与原生鲜艳度一致。
- 着色器**惰性**生成（仅当通道 ≠ 1.0 时；如果不能保证 GL 上下文，绝不在构造函数中生成），创建后立即 `setUniform`。

## 2.6 C++ 侧的版本容忍度（不锁定版本号）

- `Effect/OffscreenEffect::drawWindow`：6.8 中 `void`→`bool`，6.6 中 `QRegion`→`Region` —— 用**单一定义**解决：`auto drawWindow(…) -> decltype(effects->drawWindow(…)) override`（公开的 handler 与基类同步演进；在 `cv void` 函数中 `return <void 表达式>` 是合法的）。区域参数类型通过 `WvPaintRegion`，以 `KWIN_EFFECT_API_VERSION_MINOR >= 237` 为条件。
- **不能**在派生类体内用 `&OffscreenEffect::drawWindow`（成员指针）提取返回类型 —— GCC 将其视为对不完整类型的 protected 访问；使用公开对象的写法（`effects->`）可以编译。

### “主显示器”范围（0.3）

> **更新（0.5）：** 下文的 `activeScreen()` 代理已被替换 —— 该模式现在针对**用户选择的输出**（kwinrc 中的 `PrimaryOutput`，托盘下拉列表 / `wayvibrance primary output <名称>`），在 `effects->screens()` 中按接口名称匹配，缓存在热插拔时失效；“自动” = 第一个输出。此处保留作为原始研究的历史记录。

- 公开的特效 API **没有提供“主输出”的概念**（已安装的 `options.h`/`effecthandler.h` 中没有类似 `primaryScreen()` 的内容）。当时使用的代理是 `EffectsHandler::activeScreen()` —— 光标所在的输出 —— 公开且稳定，在只有一台“主”显示器的游戏环境中符合用户预期。
- 范围**按窗口、在每次 `drawWindow` 时**决定（`w->screen()`），因此在屏幕之间移动的窗口会自然地进入/离开特效，无需位置变化信号（公开的 6.8 API 中不存在）。范围之外：完全绕过（既没有 uniform，也没有离屏）。`redirect()` 集合（RGB 增益）仍是全局的 —— 范围外窗口的纹理处于闲置状态，由基类丢弃/重绘。

## 3. 已评估并否决的替代方案

| 途径 | 结论 |
|---|---|
| 直接使用 KMS CTM（libdrm） | ❌ 在 Wayland 上不可能（独占的 DRM master） |
| JS/QML 特效（脚本 `ShaderTrait.AdjustSaturation`） | ⚠️ 可行，但基于抓取（额外纹理），实时控制较弱（reconfigure），没有自己的 D-Bus 服务 |
| 使用自定义 GLSL 的 `OffscreenEffect`（参照 kwin-daltonismo） | ⚠️ 更重（逐窗口抓取）—— 现在**仅在特定条件下**用于 RGB 增益（见 §2.5）；未来的*真正鲜艳度*模式（保护肤色）可能会将其移至场景通道 |
| 内置渲染器上的 `multiplySaturation` | ✅ **已选用** —— 线性、没有额外通道、中性时零开销 |
| 移植到其他混成器 | ❌ 不在范围内 —— 本项目**仅面向 KDE/Plasma** |

## 3.1 版本兼容策略（项目要求）

- **代码中不锁定任何 Plasma/KWin 版本号。** 唯一的门槛是行为层面的：`supported()` 在运行时检查 OpenGL 混成，而作为下限的 `#error` 只要求 `KWIN_EFFECT_API_VERSION_MINOR >= 236`（自 KWin 6.0 起 API 所提供的版本）。
- 托盘、命令行工具以及特效自身的 `org.wayvibrance` 服务，都通过 `org.kde.KWin` 的所有权将信任锚定到**混成器进程** —— 这是混成器在每个 Plasma 6 版本（无论新旧）中都无条件拥有的唯一 D-Bus 名称。身份以 PID 为准：会话中的进程可以抢先占用任何公开名称、更换所有者，然后发送看似有效的 D-Bus 回复来伪造界面。如果锚定到名称，该进程就能通过简单的 `GetNameOwner` 检查；锚定到进程则会在任何方法到达界面之前将其拒绝。托盘在每次所有权变更时都会重新验证信任，命令行工具的 `verify_effect_owner()` 中也运行相同的检查，因此与应用保持一致。
- 插件针对已安装的 KWin 编译（`find_package(KWin REQUIRED)`，没有版本上限）。我们使用的公开 API（`WindowPaintData::multiplySaturation`、`drawWindow`、`KWIN_EFFECT_FACTORY_SUPPORTED`、`requestedEffectChainPosition`）自 KWin 6.0 起就存在，并且在 Plasma 6 内不会发生破坏性变化 —— 更新后只需用 `scripts/build.sh` 重新编译。

### `drawWindow` 签名对照（已按版本对照源码验证）

| KWin | 特效 API 次版本 | 第 5 个参数 | 返回值 |
|---|---|---|---|
| 6.0 – 6.5 | 236 | `QRegion` | `void` |
| 6.6 – 6.7 | 237 | `KWin::Region` | `void` |
| 6.8 | 237 | `KWin::Region` | `bool` |
| master (6.9-git) | 237 | `KWin::Region` | `bool` |

特效无需锁定版本即可适应这两处变化：

- **区域类型**：当 `KWIN_EFFECT_API_VERSION_MINOR >= 237` 时 `using WvPaintRegion = Region`，否则为 `QRegion`（以头文件自身定义的宏为依据，而不是猜测版本）。
- **返回类型**：声明为 `auto drawWindow(...) -> decltype(effects->drawWindow(...))`。推导出的类型在 6.0–6.7 上为 `void`，在 6.8+ 上为 `bool`，与基类一致。由于在 `cv void` 函数中 `return <void 表达式>` 是合法的，**一个定义**即可在整个范围内编译。

## 4. 参考资料

- vibrance-gui (x64christ/Vibrance-GU) 和 VibranceGUI (vibrancegui.com) —— 对标的模型（驱动 API + 配置 + 快捷键 + 托盘）。
- libvibrant / vibrant-cli —— 保留肤色的鲜艳度算法，用于未来的模式。
- EfeDursun125/kwin-saturation —— 使用 `multiplySaturation` + GUI 的 C++ 特效；证实了内置 uniform 的技术。
- Garward/kwin-saturation-effect —— 逐抓取的自定义 GLSL 着色器；记录了 CTM 在 Wayland 上不可行；2.0 ≈ NV “1023”。
- KDE/kwin `src/effect/effectloader.cpp`、`src/scene/itemrenderer_opengl.cpp`、`src/plugins/colorblindnesscorrection/*` —— 上述架构。
- develop.kde.org/docs/plasma/kwin/api —— 脚本 API（ShaderTrait 等）。

## 5. 数值标度

- 系数 1.0 = 中性（Windows：NV 576/1023 ≈ 100%）。
- 2.0 ≈ 等效于驱动的最大鲜艳度（NV 1023）。
- 托盘界面在每个滑块上提供 0–200%（特效内部限制为 [0, 2] —— 2.0 是 KWin 色彩链的真正上限；0 = 灰度）。

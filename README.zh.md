[English](README.md) | [Português](README.pt.md) | **简体中文**

<img src="tray/icons/wayvibrance.svg" width="96" alt="">

# Way Vibrance

**适用于 Linux Wayland（KDE Plasma）的数字鲜艳度 / 饱和度增强 + RGB 分通道增益 + 按应用配置** —— 相当于 Windows 上的 [vibrance-gui](https://github.com/x64christ/Vibrance-GU) / [VibranceGUI](https://vibrancegui.com)，面向没有显卡驱动调色工具的平台（即 NVIDIA 控制面板中的“数字振动控制”）。可在**任何使用 OpenGL 混成的 KDE Plasma 6 Wayland 会话**中运行：调色在 KWin 内部完成（只有混成器才拥有显示输出），以标准桌面特效的形式实现，视觉效果等同于驱动级的鲜艳度调节。

| 主窗口 | 配置编辑器 | 托盘菜单 |
|---|---|---|
| ![主窗口](docs/screenshots/app.jpg) | ![配置编辑器](docs/screenshots/profiles.jpg) | ![托盘菜单](docs/screenshots/tray.png) |

## 功能一览

- 全局鲜艳度（0–200%）+ R/G/B 分通道增益、预设值、系统托盘 + 自动启动
- **按应用/游戏配置**：使用 `app:`（app_id/WM_CLASS）或 `title:` 通配模式，每个配置都有独立的鲜艳度和增益，**按窗口**生效（即使窗口没有焦点），不增加额外的 GPU 开销
- 可自定义的全局快捷键；“仅作用于主显示器”模式可选择显示器
- 界面支持英语、巴西葡萄牙语和简体中文，跟随系统语言，也可在*设置*中选择（命令行工具仅提供英语）
- 命令行工具、持久化状态（`kwinrc`），并且**只在用户空间运行：无守护进程、无遥测**（唯一的网络请求是您通过“☰ 菜单 → 检查更新”手动触发的更新检查）
- 完整指南、D-Bus API 及所有细节：**[docs/FEATURES.zh.md](docs/FEATURES.zh.md)**

## 系统要求

- KDE Plasma 6（KWin ≥ 6.0）、Wayland 会话、OpenGL 混成。
- 已在容器矩阵中验证：Arch（KWin 6.8）、Fedora 44/45、Debian 13/14（testing）、Ubuntu 26.04/26.10 —— 使用同一份源码，不锁定版本。

## 安装

**预编译软件包**：从[最新发布](https://github.com/Machad3x/way-vibrance/releases)下载与您的发行版**及其版本完全对应**的文件 —— 特效是针对该版本的 KWin 编译的（特效 API 不保证跨版本的二进制兼容）：

- `.fc44/.fc45` RPM —— Fedora；Atomic 版本（Silverblue/Kinoite）使用 `rpm-ostree install ./way-vibrance-*.rpm`
- `.deb` —— Debian 13/14-testing（`~debian13`/`~debian14`）和 Ubuntu 26.04/26.10（`~ubuntuXX.YY`）；使用 `sudo apt install ./…deb` 安装
- `.pkg.tar.zst` —— Arch 及其衍生版（`sudo pacman -U …`）
- **仅为上游仍在支持的版本**提供软件包（例如 Ubuntu 25.04/25.10 在停止支持后已移除）。
- 如需在本地重新生成全部软件包：`scripts/package.sh`（podman 矩阵）

**或自行编译（任何受支持的发行版）：**

```
./scripts/build.sh     # 检查依赖（只安装缺少的包，绝不更新系统）
                       # → 配置 → 编译 → 安装
```

手动控制：`cmake --build build && sudo cmake --install build`。

然后**注销并重新登录**，让 KWin 载入插件（KWin 无法热替换插件二进制文件）。在*系统设置 → 桌面特效 → 外观 → Way Vibrance* 中启用，或直接启动 `wayvibrance-tray`。

## 卸载

`./scripts/uninstall.sh` —— 从当前会话中热卸载特效，并且只移除 `scripts/build.sh` 安装的内容。脚本依据构建清单（`build/install_manifest.txt`）工作，可指定安装前缀（`--prefix ~/.local`，用于非特权安装），可预览（`--dry-run`）；仅在需要时才使用 sudo。

默认**保留**您的配置并打印其路径 —— 加上 `--purge-config` 可同时从 `kwinrc` 中删除 `[Effect-wayvibrance]` 部分及其配置子组，并删除 `wayvibrancerc` 和自动启动条目。

如果是通过**软件包**安装的，请使用包管理器：`pacman -Rns way-vibrance` · `dnf remove way-vibrance` · `apt remove way-vibrance` · `rpm-ostree uninstall way-vibrance`。

## 使用

- **窗口**：侧边栏包含三个页面。*全局色彩*提供鲜艳度滑块和红/绿/蓝平衡，*应用配置*列出拥有单独数值的应用（点击即可编辑），*设置*包含快捷键、启动选项、显示器选择器和语言。可以拖动滑块、点击百分比刻度或直接输入数字；当数值不为 100% 时会出现小圆形 **↺** 按钮，只恢复该项数值。所有内容都跟随系统的浅色/深色配色方案，并可通过键盘操作。
- **托盘菜单**：开启/关闭、鲜艳度快速预设（0–200%，每档 25%）和自动启动。特效关闭时，图标会变为灰色。
- **命令行**：`wayvibrance --help` 显示全部用法（`wayvibrance 1.5`、`toggle`、`rgb …`、`primary …`、`app list|set|del|pause|resume|name|reset|focused`）。

## 重要说明

- 鼠标光标不受影响（硬件平面）；RGB 增益 ≠ 100% 时会切换到离屏路径（稍重，但开销仍然很小）。完整的[限制列表](docs/FEATURES.zh.md#已知限制)和[版本兼容性细节](docs/FEATURES.zh.md#版本兼容性)请参阅文档。
- 一切都在用户空间运行：无守护进程、无遥测；唯一的网络请求是您手动触发的更新检查（☰ 菜单 → 检查更新）；只写入 `~/.config/{kwinrc,wayvibrancerc}` —— [隐私与系统占用](docs/FEATURES.zh.md#隐私与系统占用)。
- 反作弊安全性：调色发生在桌面混成器中，在游戏提交画面*之后* —— 与游戏进程没有任何交互，与驱动的鲜艳度设置属于同一类别（[详情](docs/FEATURES.zh.md#反作弊安全性)）。

## 路线图

“真正的”鲜艳度模式、按输出设置数值、HDR、Vulkan 后端、预编译软件包/CI、OSD —— 参见 **[docs/ROADMAP.zh.md](docs/ROADMAP.zh.md)**。

## 状态

功能完整，日常使用中；当前版本 **v0.6.8** —— 发布后的加固工作，以及整个加固系列的收尾：D-Bus 信任锚定到混成器的 PID，并在所有者变更时重新验证；所有入口（包括窗口标识）都有字符串长度上限；托盘完全异步、不会卡死；通配匹配有步数预算，并在 CI 中进行版本化的模糊测试；着色器重试和缓存有上限，采用指数退避；配置以原子方式持久化，且只限于特效自己的 kwinrc 组；D-Bus 设置方法有速率限制；监视配置文件以响应外部修改；卸载程序可抵御被篡改的清单和符号链接。托盘现在采用带有独立页面的侧边栏、源自主题的卡片、显示色彩范围的鲜艳度滑块、逐项重置按钮以及跟随调色板的开关。命令行工具以 `wayvibrance` 之名提供并安装；现有的设置、应用配置和快捷键均保持不变。多发行版编译支持（Arch/Fedora/Debian/Ubuntu，绝不更新您的系统）、按版本提供的**预编译软件包**（在容器矩阵中编译并通过安装验证，由 CI 自动附加到发布）、真正的主显示器输出选择，以及英语、葡萄牙语和中文文档均继续保留。

## 开发

版本化测试（通过 `ctest --test-dir build` 以及在 CI 中运行）包括：`glob_match_test`（以冻结的 v0.6.1 参考实现对通配匹配器进行模糊测试，并检查步数预算上限）、`config_roundtrip_test`（按应用配置的序列化/反序列化往返）、`dbus_security_test`（D-Bus 所有者验证，无法确认时一律拒绝）、`i18n_test`（语言选择和翻译目录的完整性），以及控件、主题、滑块、开关和版本测试。

```
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX=/usr
cmake --build build --parallel
sudo cmake --install build
scripts/dev.sh {load|unload|toggle|status}   # 热载入到当前会话
scripts/package.sh [fedora|debian|ubuntu|arch]  # 预编译软件包 → dist/
```

翻译文件位于 `tray/translations/*.ts`。修改 `tr()` 文本后，请运行 `cmake --build build --target update_translations` 并翻译新条目。

文档（默认为英语；可通过每页顶部的链接切换到葡萄牙语或简体中文）：[功能与参考](docs/FEATURES.zh.md) · [路线图](docs/ROADMAP.zh.md) · [RESEARCH.zh.md](docs/RESEARCH.zh.md)（每项设计决策背后的 KWin API 研究）。

## AI 协助

本项目在 **AI 协助下以 vibe coding 方式编写**：代码、研究和文档均由 AI 编码代理（OpenCode）协同生成和打磨，并由维护者指导和审阅。完整的协作历史保留在 git 日志中。

## 许可证

GPL-2.0-or-later（与 KWin 兼容）。参见 [LICENSE](LICENSE)。

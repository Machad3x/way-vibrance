[English](ROADMAP.md) | [Português](ROADMAP.pt.md) | [简体中文](ROADMAP.zh.md)

# Way Vibrance — 路线图

摘自 README；[README](../README.zh.md) 中只保留摘要。返回 [README](../README.zh.md) · [功能](FEATURES.zh.md)。

1. **“真正的”鲜艳度** —— 保护肤色（[libvibrant](https://github.com/libvibrant/vibrant-cli) 算法），作为可选的着色器模式。
2. **按输出设置数值** —— 每个显示器拥有自己的鲜艳度/增益（显示器*选择器*自 v0.5.0 起已提供；按输出设置*数值*需要逐输出的 uniform 或场景通道）。
3. **HDR / 广色域的正确性** —— 感知 BT.2020 的调色。
4. **Vulkan 混成** —— 在 KWin 的 Vulkan 后端下应用饱和度/增益（目前特效在该后端下会主动拒绝载入，而不是悄无声息地不起作用）。
5. **预编译软件包** —— 通过 `scripts/package.sh` 随下一个版本提供，**每个发行版版本对应一个文件**（特效针对该版本的 KWin 编译；特效 API 不保证跨版本的二进制兼容）：
   - RPM → Fedora 44、45；在 **Fedora Atomic/Kinoite** 上使用 `rpm-ostree install` 安装 —— 已验证：KWin 6.3–6.8 只从系统插件目录载入特效，因此特效无法以用户级方式安装；
   - DEB → Debian 13 + 14（testing）和 Ubuntu 26.04/26.10 —— 仅限仍受支持的版本；停止支持的版本会被移除（25.04/25.10 在 Canonical 结束支持后已移除）；
   - PKGBUILD → Arch（AUR 式自动重新编译，每次 KWin 更新都会重新编译特效）。CI：podman 矩阵运行每一项编译；GitHub Action 可在发布标签上自动发布 `dist/`。
6. **切换配置时的声音/OSD**（与 vibrance-gui 对齐）—— layer-shell OSD。
7. CI：在推送时自动运行 podman 矩阵（arch/fedora/debian/ubuntu），并在发布标签上发布构建产物。

### 明确不在范围内
- **SteamOS 游戏会话**：gamescope 会话不运行 KWin，因此 KWin 特效无法为其中的游戏调色；特效仅适用于 SteamOS 的桌面会话。
- **Flatpak**：沙盒应用无法向宿主的 KWin 载入插件。

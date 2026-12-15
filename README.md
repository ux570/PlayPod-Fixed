<p align="center"><img src="docs/banner.png" alt="Play Pod: SMB & Local Music Player for PS5"></p>

# Play Pod (Community Enhanced / 中英双语增强版)

> **上游致谢 / Upstream Credit:**  
> 本项目基于 [**manchildtechnologies-ui/PlayPod**](https://github.com/manchildtechnologies-ui/PlayPod) 二次开发与修复（Community Enhanced Fork），原始核心架构与设计归原作者所有，继续遵循原项目 **GNU AGPL v3 or later** 协议开源。  
> This repository is a community-enhanced fork of [**manchildtechnologies-ui/PlayPod**](https://github.com/manchildtechnologies-ui/PlayPod). All original core design and credits belong to the upstream authors, and this fork remains free software under the **GNU AGPL v3 or later** license.

**Play Pod** 是一款适用于越狱 PS5 的后台音乐播放器，支持直接播放 PS5 内置存储、U 盘以及局域网电脑 / NAS（SMB）中的音乐，可在游戏或主界面随时悬浮呼出，并支持手机扫码远程遥控与无线传歌。

> **实测状态 / Tested Environment:** 已在 **PS5 固件 12.02** 实机验证运行稳定（上游原版基于 13.60 开发）。

---

## 相比原版的主要增强与修复 (What's New & Fixed)

### 1. PS5 12.02 兼容与底层稳定性修复
- **修复 12.02 启动失败**：优化控制密钥落盘逻辑（`rename()` 替代硬链接、容错目录 `fsync`、自动清理残留损坏密钥文件），解决 `Vintendo Music relay key provisioning failed closed` 导致无法启动的问题。
- **消除音频卡顿与线程竞争**：将磁盘 `.m3u` 读取与曲库排序移出全局播放互斥锁 `g_mutex`；使用无锁原子音量与二次曲线衰减；以线程安全的 `getaddrinfo()` 替换 `gethostbyname()`；全面忽略 `SIGPIPE` 保护 `SceShellUI`。
- **修复旧版加载器死锁与边界问题**：启动器改用 `poll()` 非阻塞回收管道；修复暂停切歌/拖进度条状态同步、自动跳过最多 3 首连续损坏音频、启动自动轮转过大日志、关闭时自动保存配置。
- **修复设置页首次打开空白**：优化设置面板图层隐藏与 PUI 渲染顺序，首次进入设置即可直接显示。

### 2. 完整中英双语 & 界面升级
- **中英双语实时切换**：设置页新增 `界面语言 / Language`，支持在 **简体中文** 与 **English** 间即时切换并持久化保存到 `/user/data/vintendo-native-ui/lang.conf`。
- **视觉与交互打磨**：深空半透明磨砂配色、状态胶囊动态语义着色（播放绿 / 暂停琥珀 / 警告红）、暂停时频谱自然回落、曲库列表 `▶ 正在播放` 标记。
- **累计听歌时长**：自动统计并持久化累计听歌时长，在电视顶栏与手机网页端同步显示。

### 3. 曲库管理、播放体验与 U 盘增强
- **自动切歌与随机优化**：列表播完自动切下一首；随机播放自动避免重复选中当前歌曲。
- **状态记忆**：自动保存并恢复独立音乐音量（PS5 默认 50%）、随机模式、循环模式与上次播放歌曲。
- **15 首分页对齐**：每页固定 15 首（3×5 行），彻底解决翻页出现单首孤立页的问题。
- **U 盘热插拔自动刷新 & 跨盘去重**：
  - 兼容大小写目录 `/mnt/usbX/music` 与 `/mnt/usbX/MUSIC`，自动监测 U 盘插拔及本地曲库变动并同步刷新电视/手机列表；
  - 自动按「文件名 + 文件大小」对本地存储与 U 盘中的相同副本去重，**优先保留本地副本**，拔掉 U 盘也不中断播放。
- **启动自动创建本地曲库目录**：自动确保 `/data/vintendo-music/library` 存在。
- **便捷删歌（仅限本地/U 盘，保护 SMB 共享）**：
  - 主界面顶栏新增 `✕ 删除` 按钮（也支持 `□` 快捷键），二次确认删除当前歌曲；
  - 歌曲列表选中后按两次 `△` 即可删除，高亮红底提示且自动修正播放队列位置。

### 4. 手机网页端增强
- **流式上传歌曲**：支持手机浏览器直接选择多首歌曲（MP3 / FLAC / WAV / OGG / LRC，单文件最大 150 MB）流式上传至 PS5 本地曲库，传完自动刷新曲库。
- **新建文件夹**：支持在手机网页端一键在 PS5 本地曲库创建分类子文件夹并直接上传至该目录。
- **手机端删歌 & 内存优化**：支持在手机端直接删除本地/U 盘歌曲；封面缩略图加入 80 张 LRU 缓存与 `URL.revokeObjectURL` 释放，长时间浏览不卡顿。

---

## 手柄操作说明 (Controls)

| 按键 / Button | 主播放界面 (Player) | 曲库 / 文件夹列表 (List) |
| --- | --- | --- |
| **长按 L3 + R3** | 打开 / 关闭 Play Pod | 打开 / 关闭 Play Pod |
| **↑ / ↓** | 上下切换区域与选项 | 上下选择歌曲 / 目录 |
| **← / →** | 切换顶栏按钮 / 播控 / 调节设置 | 切换字母索引或翻页 |
| **× (Cross)** | 确认 / 播放 / 暂停 | 播放歌曲 / 进入目录 |
| **○ (Circle)** | 关闭播放器（保持后台播放） | 返回上一级 |
| **□ (Square)** | 歌词面返回封面 / 二次确认删除当前歌 | 直接返回主播放界面 |
| **△ (Triangle)** | 快进 10 秒 | 二次确认删除选中歌曲 |
| **L1** | 快退 10 秒 | 上一页 |
| **R1** | 翻转封面查看 / 隐藏同步歌词 | 下一页 |

---

## 安装与使用 (Install & Usage)

### 前置条件
- 已越狱的 PS5，并已运行监听 **9021 端口** 的 ELF Loader（如 Payload Manager 中的 `ps5upload elfldr`）。

### 安装步骤
1. 前往本仓库的 **[Releases](../../releases)** 页面下载最新的 **`playpod.elf`**。
2. 将 `playpod.elf` 放入你的 Payload 启动器目录（例如 Payload Manager 的对应目录）。
3. 越狱后先开启 `ps5upload elfldr`（9021 端口），再**手动启动** `playpod.elf`。
4. 看到系统弹窗提示 **Play Pod 已就绪** 后，随时 **长按 L3 + R3** 即可呼出播放器。

> **重要提示 / Important Note:**  
> - **建议手动启动，不要将 `playpod` 加入开机自动加载**：部分越狱环境（如刚加载完 `kstuff` / `shadowmountplus`）立即向 `SceShellUI` 注入悬浮窗可能引发黑屏或进入安全模式；等自动加载全部完成后手动点击启动非常稳定。  
> - **更新版本**：覆盖新的 `playpod.elf` 后，请**彻底重启 PS5**（而非待机休眠）再重新启动，新版才会生效。

### 歌曲存放路径
- **PS5 内置存储**：`/data/vintendo-music/library`（启动时自动创建，支持子文件夹，也可通过手机网页直接上传）
- **U 盘**：根目录创建 `music` 或 `MUSIC` 文件夹（支持热插拔自动识别与刷新）
- **局域网共享 (SMB)**：打开播放器 → 顶部 **设置** → 填入电脑 / NAS 的 IP、共享文件夹名与账号密码 → **保存并连接**

### 手机遥控与传歌
打开播放器 → 顶部选择 **手机** → 用手机相机扫描电视上的二维码即可打开网页控制台（手机与 PS5 需在同一局域网，无需安装 App）。

---

## 从源码编译 (Building from Source)

本仓库已配置 GitHub Actions 自动编译流程（`.github/workflows/build-ps5.yml`），推送代码即可自动运行全部主机单元测试并交叉编译 `playpod.elf`。

如需在 Linux / WSL 手动编译，先运行主机单元测试：

```sh
./test.sh
```

交叉编译 PS5 版本需要 [ps5-payload-sdk](https://github.com/ps5-payload-dev/sdk)、LLVM 18，以及 PS5 静态构建的 `libsmb2 6.1.0` 和 `OpenSSL 3`：

```sh
PS5_PAYLOAD_SDK=/path/to/ps5-payload-sdk LIBSMB2_DIR=/path/to/libsmb2 OPENSSL_DIR=/path/to/openssl ./build.sh
```

---

## 致谢与许可协议 (Credits and License)

- 原项目 / Upstream Project: [**manchildtechnologies-ui/PlayPod**](https://github.com/manchildtechnologies-ui/PlayPod)
- 悬浮窗框架 / Overlay Base: [**dcord**](https://github.com/abhi245y/dcord)
- 第三方组件清单见 [NOTICE.md](NOTICE.md)。
- Play Pod is free software under the [**GNU AGPL v3 or later**](LICENSE).

Play Pod is an unofficial project. It is not affiliated with or endorsed by Sony Interactive Entertainment. "PlayStation" and "PS5" are trademarks of Sony Interactive Entertainment Inc. Use it at your own risk.

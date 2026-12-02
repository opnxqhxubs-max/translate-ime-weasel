# translate-ime-weasel（翻译输入法 — Windows 输入法端）

[![Release](https://img.shields.io/github/v/release/opnxqhxubs-max/translate-ime-weasel)](https://github.com/opnxqhxubs-max/translate-ime-weasel/releases/latest)
[![CI](https://github.com/opnxqhxubs-max/translate-ime-weasel/actions/workflows/ci.yml/badge.svg)](https://github.com/opnxqhxubs-max/translate-ime-weasel/actions/workflows/ci.yml)
[![License: GPL-3.0](https://img.shields.io/badge/License-GPL--3.0-blue.svg)](LICENSE.txt)

本仓库是 **[translate-ime（翻译输入法）](https://github.com/opnxqhxubs-max/translate-ime)** 的 Windows 输入法组件（TSF 前端 + Rime 服务端 + NSIS 安装包），基于 [小狼毫（rime/weasel）](https://github.com/rime/weasel)（上游 `0.17.4`）以 GPL-3.0 协议 fork 改造。

> **新手请直接前往主仓库**：完整安装教程（3 分钟极速上手）、本地翻译服务 `TranslatorAgent` 下载、模型配置、雾凇拼音与卸载说明全部维护在主仓库 **[opnxqhxubs-max/translate-ime](https://github.com/opnxqhxubs-max/translate-ime)**。

---

## 快速下载

- **输入法安装包**：前往本仓库 [Releases](https://github.com/opnxqhxubs-max/translate-ime-weasel/releases/latest) 下载 `translate-ime-*-installer.exe`。
- **配套翻译服务（必装）**：前往主仓库 [translate-ime Releases](https://github.com/opnxqhxubs-max/translate-ime/releases/latest) 下载 `TranslatorAgent-*-win-x64.zip`。

---

## 相比上游小狼毫的主要改动（`translate-ime` 分支）

1. **翻译模式与候选菜单（`RimeWithWeasel`）**：
   - 新增每个输入会话独立的中文翻译缓冲、`Ctrl+Shift+6` 翻译开关、后台异步 WinHTTP 翻译客户端（携带本机 `auth.token` 鉴权）、以及「正式 / 口语 / 原文」与中文回译候选菜单。
2. **TSF 自动刷新与密码框保护（`WeaselTSF` / `WeaselIPC`）**：
   - 新增 `WEASEL_IPC_REFRESH` 异步轮询刷新机制与刷新代数防串包；通过 `GUID_PROP_INPUTSCOPE` 检测密码框并发送 `WEASEL_IPC_SET_PASSWORD_FIELD` 暂停翻译与清空缓冲。
3. **与正版小狼毫完全隔离共存**：
   - 独立的 TSF CLSID / GUID、系统 DLL（`translateime.dll`）、服务端进程（`TranslateIMEServer.exe`）、注册表（`Software\TranslateIME`）、命名管道（`TranslateIMENamedPipe`）、互斥量、服务名、日志目录（`%TEMP%\rime.translateime`）和默认用户目录（`%APPDATA%\TranslateIME`）。
   - 已移除 WinSparkle 自动更新（避免误将本输入法「更新」回正版小狼毫）。
4. **安全加固**：
   - 命名管道 ACL 收紧为当前用户 SID 与 AppContainer 权限，按客户端 PID 绑定会话归属，并禁止沙盒/AppContainer 进程执行关服与维护指令；高权限宿主进程中不自动提权拉起服务端。

---

## 从源码构建

完整构建依赖见 [INSTALL.md](INSTALL.md)（Visual Studio 2022 + MSVC v143 / ATL / MFC、Boost 1.84、librime、NSIS 3.11）：

```bat
install_boost.bat
build.bat boost arm64
pwsh -File get-rime.ps1 -use dev
build.bat data
build.bat arm64 installer
```

安装包生成在 `output\archives\translate-ime-*-installer.exe`。如使用 Visual Studio 2026，可使用主仓库中的 `tools\build-weasel.bat`。

---

## 问题反馈与安全政策

- **Bug 反馈 / 使用问题**：请提交到主仓库 [opnxqhxubs-max/translate-ime/issues](https://github.com/opnxqhxubs-max/translate-ime/issues)（请勿向原版小狼毫上游反馈本 fork 的问题）。
- **Code signing policy**：见主仓库 [Code signing policy](https://github.com/opnxqhxubs-max/translate-ime#code-signing-policy)。

---

## 致谢与许可

本项目遵循 **GPL-3.0** 协议（见 [LICENSE.txt](LICENSE.txt)），衷心感谢 Rime 与小狼毫上游团队及所有开源贡献者：

- 上游项目：[rime/weasel](https://github.com/rime/weasel)（GPL-3.0）、[rime/librime](https://github.com/rime/librime)（BSD-3-Clause）
- 依赖组件：[Boost](https://www.boost.org/)（BSL-1.0）、[OpenCC](https://github.com/BYVoid/OpenCC)（Apache-2.0）、[LevelDB](https://github.com/google/leveldb)（BSD-3-Clause）、[yaml-cpp](https://github.com/jbeder/yaml-cpp)（MIT）、[marisa-trie](https://github.com/s-yata/marisa-trie)（BSD-2-Clause / LGPL-2.1）、[google-glog](https://github.com/google/glog)（BSD-3-Clause）、[curl](https://curl.se/)（MIT/X）、[7-Zip](https://www.7-zip.org/)（LGPL-2.1+）、[plum](https://github.com/rime/plum)（LGPL-3.0）

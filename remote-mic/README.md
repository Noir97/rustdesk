# Remote microphone lab

[中文说明](#中文说明) · [Releases](https://github.com/Noir97/rustdesk/releases) · [Issues](https://github.com/Noir97/rustdesk/issues) · [Pull requests](https://github.com/Noir97/rustdesk/pulls)

This is an independent, experimental fork of [RustDesk 1.5.5](https://github.com/rustdesk/rustdesk/tree/1.5.5). Synthetic audio has reached a system input on an Apple Silicon Mac. Full desktop sessions and installable binaries remain unverified. The repository [licence](../LICENCE) applies.

## What to try

Run the offline test first. It exercises the audio plug-in in an isolated test process, without changing the default audio device, installing a driver or opening a real microphone. It requires an existing macOS developer toolchain, plus Opus headers and a static library for the test. Set OPUS_PREFIX to the existing Opus prefix if needed.

```sh
cd remote-mic
./build.sh
./test.sh
```

An Apple Silicon run passed 2,000 synthetic 10 ms Opus packets at five sample rates, each in mono and stereo. The decoded 48 kHz mono samples matched the frames read back through the plug-in. The harness also checks timestamps, wraparound, underruns, two active clients and restart. The x86_64 slice was compiled only. This harness does not test Core Audio registration, CPAL, networking, UI or real speech.

## Cross-machine lab results

A Windows x64 test program generated tones and silence, encoded them as Opus and sent RustDesk voice and audio messages over SSH. A test process on macOS passed the messages through a local RustDesk stream into the connection handler with an existing session simulated. The receiver used CPAL to feed the installed RD Mic Lab device. An independent Core Audio process verified the virtual input by UID and transport type. Neither side opened a physical microphone.

This exercised call acceptance, permission denial, single-session enforcement, loss of audio permission and disconnect. It did not exercise the Windows desktop app, real authentication, a direct or relayed desktop connection, the local consent UI or a third-party meeting app.

The receiver prebuffers 120 ms of audio and skips samples whose playback time has passed. A long network stall still causes a gap. To run the regression on a Mac with the RustDesk build dependencies ready, use the following command from the repository root. It needs no audio device.

```sh
cargo test --locked --lib server::remote_mic::tests
```

## How the prototype works

1. A controller requests an ordinary RustDesk voice call. No new network message or server is required. The first target is Windows x64. macOS controllers should use the same voice-call path and still require their own hardware and permission checks.
2. On a controlled Mac, the local connection manager can select the remote microphone option instead of ordinary two-way talk. The service checks the pending call, desktop session, audio permission and single-connection limit before accepting it.
3. The dedicated worker decodes Opus to 48 kHz mono and targets the enumerated RD Mic Lab output. The virtual device loops this feed to its input. The user selects that input in the receiving app, or as the Mac input if desired. The feature never automatically switches the system defaults. While active, the Mac's outgoing audio is suppressed.
4. The route stops on hang-up, loss of permission or session teardown. A device with no feed should return silence. Select the original input again if it was changed manually.

## Before live use

- Treat incoming speech as sensitive. Use consenting participants, an isolated test Mac and non-sensitive samples. The controller still sees a voice call and cannot tell how a remote app will use the audio. Add explicit notice before wider use.
- This is a shared virtual loopback. Other processes may write to it and recording-capable apps may read from it. The prototype matches a unique device name and stream format. Bind the device UID and restrict producers before release. The locally built driver is ad hoc signed. Do not distribute it as a trusted installer.
- Confirm which microphone is active on the controller. Check device loss and make capture stop if the physical microphone disappears. The upstream audio service can otherwise select a fallback device or loopback.
- For meetings that require simultaneous return audio, separate the system-audio path from the injected mic and verify echo isolation. This prototype intentionally mutes that path.

## Build and test contributions

Use the [pinned desktop build steps](../.github/workflows/flutter-build.yml) and [bridge definitions](../.github/workflows/bridge.yml) for the target architecture, including the submodule and locked dependencies. The new local FFI entry requires matching native bridge files. The Apple Silicon build uses the Flutter 3.44.9 patches, Rust 1.81, CocoaPods and arm64-osx dependencies. Test the Flutter UI, the Rust library with the platform feature set and the offline driver separately. Do not run publishing jobs for local work.

Please target **Noir97/rustdesk → mic-redirection** when opening pull requests. Include the OS, architecture, controller and receiver versions, audio device format, transport and a minimal reproduction. Omit access IDs, passwords, network addresses, personal audio, screenshots of private sessions and unredacted logs.

| Review area | Existing paths affected | What to check |
| --- | --- | --- |
| Call lifecycle | src/server.rs, src/server/connection.rs | macOS-only module and session hooks gate incoming media, suspend return audio and handle teardown. Verify ordinary voice, deny, mute, disconnect, simultaneous sessions and reconnect. |
| Local consent | src/ipc.rs, src/ui_cm_interface.rs, src/flutter_ffi.rs | Carry the explicit local choice and active state to the service and UI. Check old clients still use ordinary calls. |
| Flutter | flutter/lib/desktop/pages/server_page.dart, flutter/lib/models/server_model.dart, flutter/lib/web/bridge.dart | Present the Mac choice, reflect the state and keep a corresponding unsupported web method. Check narrow layout and localization. |
| New code | src/server/remote_mic.rs, remote-mic/ | Verify correct endpoint, no speaker fallback, hardware loss, silence and long-running drift. |

## Release checklist

The download location for this fork is [GitHub Releases](https://github.com/Noir97/rustdesk/releases). Until a tested binary is attached, GitHub's source archives are for developers only.

- Build from a recorded commit. Verify HAL enumeration, device selection in at least two apps and clean removal. Verify desktop microphone permission on each controller.
- Exercise a real Windows-to-Mac session, then Mac-to-Mac. Test direct and relayed connections, normal voice calls, denied requests, mute, headset removal, sleep and reconnect. Confirm no feedback or unintended recording.
- Record supported architectures, restrictions, measured latency and test evidence. Resolve signing, distribution permissions, branding and licence requirements before shipping. Attach checksums, matching source and rollback instructions. Mark early builds as pre-releases.

## 中文说明

从 [Releases](https://github.com/Noir97/rustdesk/releases) 查看本分支后续发行包。目前只有实验源码。原版安装包不包含本功能，GitHub 自动生成的源码压缩包也不能直接安装。

1. 已有 Apple 开发工具与 Opus 的 Mac 可以先跑上面的离线测试。不需要系统安装驱动，不使用真实麦克风。
2. 设计上由控制端发起语音通话，被控 Mac 明确选择“远端麦克风”，再让目标应用选择 RD Mic Lab 输入。仅支持单向验证，Mac 回传声音会暂停。普通语音接听仍是单独选项。
3. Windows 合成音已通过测试连接进入 Mac 上安装的 RD Mic Lab，独立进程从系统输入读回了测试音。跨机传输采用 SSH，尚未通过两个桌面客户端建立会话。接收端预缓冲 120 毫秒，长时间卡顿仍可能丢音。还需验证真实会话、录音应用、静音、拔耳机和重连。两台 Mac 之间的系统声音传输也应与麦克风重定向分开验收。
4. 欢迎向本仓库的 mic-redirection 分支提交 PR。请附系统版本、设备格式、复现步骤和测试结果，避免上传连接凭据、原始录音和未脱敏日志。

# Remote microphone lab

[中文说明](#中文说明) · [Releases](https://github.com/Noir97/rustdesk/releases) · [Issues](https://github.com/Noir97/rustdesk/issues) · [Pull requests](https://github.com/Noir97/rustdesk/pulls)

This is an independent, experimental fork of [RustDesk 1.5.5](https://github.com/rustdesk/rustdesk/tree/1.5.5). [Developer preview 0.1.0-alpha.1](https://github.com/Noir97/rustdesk/releases/tag/remote-mic-0.1.0-alpha.1) includes the Windows x64 and Mac arm64 applications, a separate experimental HAL driver, build records and checksums. Read the setup and removal notes before testing. The repository [licence](../LICENCE) applies.

## What to try

Run the offline test first. It exercises the audio plug-in in an isolated test process, without changing the default audio device, installing a driver or opening a real microphone. It requires an existing macOS developer toolchain, plus Opus headers and a static library for the test. Set OPUS_PREFIX to the existing Opus prefix if needed.

```sh
cd remote-mic
./build.sh
./test.sh
```

An Apple Silicon run passed 2,000 synthetic 10 ms Opus packets at five sample rates, each in mono and stereo. The decoded 48 kHz mono samples matched the frames read back through the plug-in. The harness also checks timestamps, wraparound, underruns, two active clients and restart. The x86_64 slice was compiled only. This harness does not test Core Audio registration, CPAL, networking, UI or real speech.

## Cross-machine lab results

A complete Windows desktop test build connected with `--connect` to an isolated Mac RustDesk server over direct TCP inside an SSH tunnel. It authenticated, decoded a generated desktop frame and initiated a voice call. The Mac connection manager accepted it through the Dart bridge. An independent Core Audio detector read the virtual input. Six seconds and sixty seconds both passed, including 4,200/4,200 sampled tone windows and 30/30 post-stop silence windows in the long run.

These tests used an instrumented controller, generated test tones, an isolated display source and programmatic call controls. The Mac attenuated the test signal before virtual output and the detector normalized it in memory. The preview binaries have normal input and gain. Both passed version checks. The synthetic tests did not measure speech quality, exercise a relay, verify recognition or test two people using unmodified desktop binaries together.

**Other audio sessions may hear the signal.** A test tone was reported audible during a separate concurrent remote session. The exact route remains unconfirmed. Use an isolated test setup with no other system audio capture or remote sessions.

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

Use the assets on the [pre-release page](https://github.com/Noir97/rustdesk/releases/tag/remote-mic-0.1.0-alpha.1). The following checks remain for wider use.

- Build from a recorded commit. Verify HAL enumeration, device selection in at least two apps and clean removal. Verify desktop microphone permission on each controller.
- Exercise a real Windows-to-Mac session, then Mac-to-Mac. Test direct and relayed connections, normal voice calls, denied requests, mute, headset removal, sleep and reconnect. Confirm no feedback or unintended recording.
- Record supported architectures, restrictions, measured latency and test evidence. Resolve signing, distribution permissions, branding and licence requirements before shipping. Attach checksums, matching source and rollback instructions. Mark early builds as pre-releases.

## 中文说明

从 [Releases](https://github.com/Noir97/rustdesk/releases) 查看本分支后续发行包。目前提供 Windows x64、Mac arm64 和单独的实验驱动，均未做正式签名发行。原版安装包不包含本功能，GitHub 自动生成的源码压缩包也不能直接安装。

1. 已有 Apple 开发工具与 Opus 的 Mac 可以先跑上面的离线测试。不需要系统安装驱动，不使用真实麦克风。
2. 设计上由控制端发起语音通话，被控 Mac 明确选择“远端麦克风”，再让目标应用选择 RD Mic Lab 输入。仅支持单向验证，Mac 回传声音会暂停。普通语音接听仍是单独选项。
3. Windows 实验客户端已在真实桌面协议会话里完成临时口令登录、测试画面解码和虚拟输入传输。未验证真实语音、语音识别和中继。并行运行的其他远程会话可能听到虚拟输入的声音。请先停止其他系统音频采集，不要传输敏感内容。接收端预缓冲 120 毫秒，长时间卡顿仍可能丢音。
4. 欢迎向本仓库的 mic-redirection 分支提交 PR。请附系统版本、设备格式、复现步骤和测试结果，避免上传连接凭据、原始录音和未脱敏日志。

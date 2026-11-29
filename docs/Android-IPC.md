# suyu Android 多进程 IPC 架构

本文档描述 suyu Android 版的进程架构、IPC 协议与代码生成流程。
该架构参考 citrus 模拟器（`d5ccad5a` / `05f5bee6`），序列化层采用
protobuf（v21.12，最后一个无 abseil 依赖的版本），替代了 citrus 的
AIDL + Binder 符号替换方案。

## 1. 进程模型

Switch 游戏需要独占大段虚拟地址空间（NCE 2^38 / 常规 2^39 字节），
这与 Android 应用进程的地址空间布局冲突。因此模拟器核心运行在独立的
**后端进程**中：

```
┌─────────────────────────────┐   ┌──────────────────────────────┐
│  前端进程 (zygote 派生)        │   │  后端进程 (fork + fexecve)     │
│  org.suyu.suyu_emu            │   │  libsuyu.so (可执行文件改名)    │
│                               │   │                              │
│  UI / Compose / 设置 / 输入    │◄─►│  模拟器核心 (core/video/audio) │
│  BackendApi ── socketpair ──  │   │  Binder 实现持有者             │
│  FrontendDispatcher           │   │  dynarmic / NCE recompiler    │
└─────────────────────────────┘   └──────────────────────────────┘
```

- 后端以 `fork()` + `fexecve()` 启动（`android_jni.cpp: createBackend`），
  入口为 `src/android/app/src/main/jni/main.cpp`，设置
  `PR_SET_PDEATHSIG = SIGKILL`：前端死亡时后端自动被内核回收。
- Android 构建系统只打包 `.so`，因此后端可执行文件通过
  `set(CMAKE_EXECUTABLE_SUFFIX ".so")` 命名为 `libsuyu.so`，以 jniLibs
  方式随 APK 分发。
- 地址空间由 `src/preload/preload.cpp`（LD_PRELOAD + 链接进后端）在
  构造器中于低地址固定保留整个 guest 地址空间
  （`MAP_FIXED_NOREPLACE`）。**保留失败则后端 main() 直接拒绝启动**，这
  使得 guest→host 恒等映射成为结构性前提（见第 6 节）。

## 2. IPC 协议

### 2.1 单一来源：suyu_ipc.proto

`src/android/app/src/main/proto/suyu_ipc.proto` 是协议的唯一来源：

- `BackendMethod`（218 个方法）+ `IBackend` 各方法的
  `XxxRequest` / `XxxReply`：前端 → 后端调用；
- `FrontendMethod`（21 个方法）+ `IFrontend` 各方法的
  `XxxRequest` / `XxxReply`：后端 → 前端回调；
- 6 个结构体消息（`GameDir` / `OverlayControlData` / `PlayerInput` /
  `Patch` / `KeyboardConfig` / `KeyboardData`）及配套枚举。

空 `Reply` 表示单向调用（无返回值）；带 `value` 字段的 `Reply` 表示
值返回。proto3 无法表达的少量 AIDL 级语义（byte/char 宽度、
`PlayerInput[10]` 定长数组）由生成器内的 `FIELD_OVERRIDES` 表声明。

### 2.2 帧格式与通道

socketpair 上的帧协议（`jni/android_protocol.h`）：

```
int32 header { method, size } + size 字节 protobuf payload
  method > 0  调用
  method < 0  应答（取负的被调方法号）
  method == 0 对端关闭
```

- **fd 3**：fork 时由前端 `dup2` 到后端固定 fd，是唯一的引导通道；
- **每线程消息 socket**：后端任意线程首次收发时惰性创建一对
  socketpair，经 fd 3 以 `SCM_RIGHTS` 把一端发给前端，本线程保留
  另一端（`GetThreadMessageSocket()`，`thread_local`）。前端为每个
  收到的 fd 起一个服务线程（`Backend.kt: onFileDescriptorEvents`）；
- **专用通道**：启动时按序创建 `hardwareBufferFd`（前端送
  AHardwareBuffer 帧）与 `vibratorFd`（后端写震动参数），前端在
  Looper 上以 `OnFileDescriptorEventListener` 非阻塞服务。

### 2.3 嵌套调用（重入）

等待应答的循环内若收到正向 method，说明对端在处理中又反向发起了
调用，必须就地处理，否则死锁：

- 后端侧：`TransactFrontend()`（`jni/ipc_transport.h`）收到正 code 时
  本地 `DispatchBackendCall()` 并以取负 code 回送结果，然后继续等待；
- 前端侧：`Backend.transact()`（`Backend.kt`）对称实现；
- 前端 UI 线程发起后端调用时通过 `postToMainLooper` 递归回退，
  保证 UI 线程仍能 serve 后台来的嵌套回调。

### 2.4 回调路径（后端 → 前端）

后端经 `FrontendClient::Instance().Xxx(...)`（`jni/frontend_client.h`，
protogen 生成）发起调用；前端 `FrontendDispatcher.dispatch()` 按 method
id 分发到 Kotlin `Frontend` 实现（进度条、软键盘、退出模拟等 21 个
方法）。`NativeLibrary_startMainLooper` 是后端 main() 发出的第一个
调用，其出参作为后端进程退出码。

### 2.5 SAF 内容 URI 的处理（后端无 JVM）

游戏路径、密钥安装等前端选出的 `content://` 文档，后端按桌面路径的
文件系统规则无法打开。统一走 fd 引导：后端
`Common::FS::Android::OpenContentUri()`（`jni/fs_android.cpp`）经
`FrontendClient::NativeLibrary_openContentUri` 反向调用让前端用
ContentResolver 打开文档，fd 由前端经引导通道 `SCM_RIGHTS` 送达后端，
后端直接读该 fd。典型用例：

- `common/fs/file.cpp` 打开游戏/固件文件（只读）；
- `FirmwareManager::InstallKeys`（`frontend_common/firmware_manager.cpp`）
  把选中的 prod.keys 流式复制进 keys 目录——URI 无文件名，显示名扩展
  名校验在前端 Kotlin 完成（`NativeLibrary.installKeys`），`extension`
  参数兼作目标文件名。

与 citrus 的差异（本项目的优雅化）：

| citrus | suyu |
|---|---|
| `#define AIBinder_transact` 符号劫持 + 内联 AIDL 生成 cpp | 显式 `TransactFrontend()`，无 Binder 层 |
| AParcel 手工 marshal 字节流 | protobuf 序列化，schema 单一来源 |
| 分发逻辑藏在 AIDL 生成代码 | `FrontendDispatcher`/`FrontendClient` 由 protogen 生成 |

## 3. 代码生成（protogen）

改接口只需编辑 `suyu_ipc.proto` 的 method 枚举与对应 Request/Reply
消息，然后运行：

```
python scripts/protogen.py
```

生成 8 件产出：

| 文件 | 内容 |
|---|---|
| `jni/binder.h` | 后端实现持有者（纯 native 类型，218 方法） |
| `jni/backend_dispatch.h/.cpp` | method id → Binder 方法分发 + proto↔native 转换 |
| `jni/ipc_converters.h/.cpp` | 6 个结构体的 proto↔native 双向转换 |
| `jni/frontend_client.h` | 后端→前端 RPC 客户端（21 方法） |
| `BackendApi.kt` | 前端类型安全客户端（`Backend.stub.xxx`） |
| `FrontendDispatcher.kt` | 前端回调分发 |

proto 本身的编译由构建系统自动完成：

- **Java lite**：Gradle `generateProto` 任务（`build.gradle.kts`）
  以 Maven artifact 方式解析 protoc（阿里云镜像，含 classifier 选
  平台可执行文件），挂入 `preBuild`，输出注册为源码目录；
- **C++**：CMake `add_custom_command` 调用 configure 期下载的
  protoc 生成 `suyu_ipc.pb.cc` 编入 `libsuyu`；
- **protobuf 运行时**：CPMUtil 从 gitee 镜像拉 v21.12 源码
  （`cpmfile.json` 锁定 sha512），仅编译 lite runtime。

## 4. 前端调用后端（JNI → RPC）

原 suyu 的 JNI 入口全部封装为 RPC：

```
Kotlin Backend.stub.NativeLibrary_xxx(...)
  → Backend.transact() ──socketpair──► JNI (I[I)[B / (II[B)V 两种通用签名)
  → TransactBackend → backend_dispatch.cpp → Binder::Instance() 实现
```

JNI 面收敛为 `nativeSendMessage/nativeRecvMessage` 两个通用函数，
新增 IPC 方法不需要任何 JNI 改动。

## 5. 构建要点

- `ndkVersion = 28.2.13676358`（NDK r28 的 C++20 工具链）；
- `build.gradle.kts`：`aidl` 已关闭，`packaging.jniLibs.useLegacyPackaging`
  保留（libadrenotools 自定义驱动加载依赖）；
- `settings.gradle.kts` 不要引入 google()/gradle 插件仓库的 protobuf
  插件（镜像不可用），protoc 一律走 Maven artifact 手工调用；
- `libprotobuf-lite` 目标单独 `-w`：suyu 全局 `-Werror=all` 与
  protobuf 21.12 的上游代码冲突，第三方库静默警告，自身代码保持严格。

## 6. 恒等映射：guest 地址 = host 地址（无偏移）

参考 citrus `05f5bee6`，但保留了 suyu 多平台桌面构建所需的通用
机制，仅在 Android 侧结构性归零：

- libpreload 在低地址固定保留整个 guest 地址空间（见第 1 节），
  保留失败后端拒绝启动 ⇒ **偏移恒为 0 是启动前提，不是运行期假设**；
- `arm_dynarmic_32/64.cpp`（Android 分支）：
  `config.fastmem_pointer = std::optional<uintptr_t>{0};`
  JIT 的 `Xfastmem` 基址寄存器装载 0，访存指令为 `[Xfastmem + Xaddr]`
  即纯 guest 地址，无任何基址加法；
- `memory.cpp`：Android 下不再向页表记录 arena 指针
  （`fastmem_arena` 仅桌面路径使用）；
- `gdbstub` 的 `fastmem` 调试命令在 Android 下报告 identity 区间。

桌面（Windows/Linux）没有 libpreload 固定映射，仍走
`ChooseVirtualBase` + 非零 arena 基址的通用路径，不受影响。

## 7. 文件索引

| 路径 | 作用 |
|---|---|
| `src/android/app/src/main/proto/suyu_ipc.proto` | 协议单一来源 |
| `scripts/protogen.py` | 代码生成器 |
| `src/android/app/src/main/jni/main.cpp` | 后端进程入口 |
| `src/android/app/src/main/jni/android_protocol.h` | 帧协议 + SCM_RIGHTS |
| `src/android/app/src/main/jni/ipc_transport.h` | TransactFrontend + 嵌套分发 |
| `src/android/app/src/main/jni/android_jni.cpp` | JNI + fork/fexecve |
| `src/preload/preload.cpp` | guest 地址空间固定保留 |
| `.../java/org/yuzu/yuzu_emu/Backend.kt` | 前端：通道管理 + serve/transact 循环 |
| `.../java/org/yuzu/yuzu_emu/Frontend.kt` | 前端回调实现（21 方法） |

## 8. 故障排查

### 8.1 案例：keys"安装成功"但固件/游戏全部不可用（密钥代数过旧）

**现象**（多进程版与官方对照版真机上完全一致）：

- 通过 SAF 安装 prod.keys，前端显示成功；
- 固件安装流程走完后，设置里仍显示"固件未安装"；
- 游戏列表扫描时后端进程崩溃于 `m_body_storage != nullptr` 断言；
- 游戏启动后无任何 Loader 日志、卡死。

**根因**：keys 文件本身**是真的**（与公开已知良好的转储逐值一致），但它有覆盖上限——
keys 文件中 master key 的序号是**十六进制**（`master_key_14` = 0x14 = 十进制 20，
即 NCA revision 0x14），覆盖到约 21.x 固件。而固件 23.5.0 的 NCA 是
revision 0x16，需要 `master_key_16`，超出范围 → 密钥区（key area）密钥无法推导 →
**NCA 内容体解不开**。（教训之一：别把 keys 文件的十六进制序号当十进制读，
否则会错误地把上限算成"15.x"。）注意区分两层加密：

- **NCA 头**用静态 `header_key` 加密——这个 key 所有主机通用且早已公开，所以头能解开；
- **NCA 内容**用由对应代 `master_key` 派生的密钥区密钥加密——代数超出 keys 文件就失败。

suyu 判定"固件已安装"的依据是能否真正打开 MiiEdit NCA 的内容 → 内容解不开 →
显示未安装。游戏扫描/启动同理。"安装成功"的假象来自弱校验：

- keys 安装只调用 `AreKeysPresent()`（仅查存在性）；
- 固件安装只统计 `.nca` 文件个数，不逐个解密验证。

**鉴别方法**（本案的教训是：不要自己手搓 XTS 测试下结论）：

1. 用 **hactool -k prod.keys xxx.nca** 做决定性验证——它输出的 NCA3 magic 和
   fixed-key signature 即证明 keys 与文件匹配；
2. 比对 keys 文件最高 `master_key_NN` 与目标固件/游戏所需 key generation
   （固件 X.0 大致对应 master_key_{X-1}）；
3. 手搓 XTS 极易在 tweak 编码、半区顺序、扇区编号上犯错，曾因此把真 keys 误判为
   假 keys（本案例的教训）。

**结论与处置**：模拟器代码无辜，keys 也是真品，只是公开 keys 追不上新固件。
须用 **Lockpick_R2** 在固件版本 ≥ 目标游戏/固件要求的**已破解真机**上转储
（主机的 master_key 覆盖到自己固件版本为止），才能得到 master_key_15+。
对照测试时，"固件/游戏不可用"类症状应先核对密钥代数，再怀疑 IPC。

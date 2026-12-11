# otp：纯 C 写的 Android 两步验证器

[English](README.md) | **中文**

功能类似 Google Authenticator 的 TOTP 验证器，整个 APP 用 C 写成，能用相机扫二维码，界面有中文和英文。

| | |
| --- | --- |
| APK | 约 230 KB，包含 arm64-v8a、armeabi-v7a、x86_64 三种架构 |
| Java / Kotlin | 0 行：`hasCode="false"`，没有 `classes.dex` |
| Gradle | 不用：`build.sh` 直接调用 clang、aapt2、zip、zipalign、apksigner |
| 第三方依赖 | 0：`libotp.so` 只链接 Android 系统库 |
| 网络权限 | 没有：唯一的权限是相机 |

以上每一项都由 `./build.sh audit` 在每次构建时自动检查，不通过的 APK 不会被发布流程发布。

<p align="center">
  <img src="docs/screenshots/zh-list.png" alt="账户列表界面（6 位与 8 位 TOTP 验证码）" width="260">&nbsp;&nbsp;
  <img src="docs/screenshots/zh-add.png" alt="添加账户界面与内置 Base32 键盘" width="260">
</p>
<p align="center"><sub>官方 <code>otp-v1.0.0.apk</code>，演示账户。应用在手机上禁止截屏，这些图是在电脑上从模拟器的显示画面采集的。文字使用手机的系统字体，不同手机上字形不同。</sub></p>

## 下载与校验

正式版由 GitHub Actions 从版本 tag 对应的公开源码编译，在同一次运行中签名，连同 `SHA256SUMS.txt` 发布在 [Releases](https://github.com/acuens/otp/releases) 页面。安装前建议校验：

```sh
sha256sum -c SHA256SUMS.txt                           # 文件完整
gh attestation verify otp-v1.0.0.apk --repo acuens/otp   # 由本仓库的工作流构建
apksigner verify --print-certs otp-v1.0.0.apk         # 签名证书 SHA-256
```

- `SHA256SUMS.txt` 里的 SHA-256 必须和文件一致。Windows 上可以用 `Get-FileHash otp-v1.0.0.apk`。
- `gh attestation verify`（[GitHub CLI](https://cli.github.com/)）检查 GitHub 的构建溯源证明：证明这个 APK 由本仓库的发布工作流构建，并写明它来自哪个提交。
- 签名证书的 SHA-256 写在每个版本的发布说明里，所有版本都相同。如果哪天不一样了，不要安装。Android 系统本身也会拒绝用另一把密钥签名的更新。

自己编译的 APK 用的是自己的密钥，和正式版不能互相覆盖安装，只能先卸载，而卸载会清空所有账户。

## 功能

- **账户列表**：大号验证码 + 倒计时饼图，剩余 5 秒时变红。
- **点验证码复制**。Android 13+ 上会标记为敏感内容，系统剪贴板浮层只显示 `••••••`。
- **长按账户删除**，删除前要确认。
- **添加账户**有三种方式：
  - **扫描二维码**：
    - 网站给的 `otpauth://` 二维码，识别后自动填好名称、密钥、位数（6–8）和周期，核对后点保存。
    - Google 验证器的"转移账户"二维码，直接批量导入。分成多张码时会提示扫描下一张。已有的账户自动跳过。
    - 光线暗时可以开手电筒（手机支持的话）。
  - **粘贴**：`otpauth://` 链接、导出链接或 Base32 密钥。
  - **手动输入**：
    - 账户名称点开后是系统输入框，搜狗、Gboard、手写、语音都能用，可以输入中文。
    - 密钥用 APP 自带的键盘，只有 Base32 用到的 A–Z 和 2–7。密钥不经过第三方输入法，避免被记录或上传；也支持物理键盘。
  - 输入密钥时会实时显示当前验证码，可以先和网站核对再保存。
- **中文**：
  - 界面跟随系统语言，中文系统显示中文，其他显示英文。
  - 账户名可以是任何文字，包括中文、生僻字和 emoji，用的是手机自己的字体。
- **应用锁**：用手机自己的锁屏来验证，指纹或锁屏密码、PIN、图案都行。
  - **何时要求验证**：每次打开都要验证。只要 APP 离开前台就立即上锁，包括按 Home 键、切到别的应用、关闭程序、关屏，没有宽限时间。刚解开手机也不能代替这次验证。
  - **例外**：申请相机权限的系统弹窗不算离开；但如果在弹窗时按 Home 键离开，照样上锁。
  - **防绕过**：验证结果由系统的 Android Keystore 判定，APP 只有在系统认可"刚刚验证过"时才解锁，靠关掉验证界面绕不过去。
  - **上锁时**：正在扫码会停止相机；填了一半的表单会被锁定界面盖住，但不会清空，解锁后原样回来。
  - **没设锁屏的手机**：应用锁不启用，启动时会提示。
- **防截屏**：截屏、录屏都会被拦截，最近任务里也看不到内容（`FLAG_SECURE`）。扫码时的相机画面也受保护。
- 支持 Android 7.0+（API 24），包含 arm64-v8a、armeabi-v7a、x86_64 三种架构。

## 安全说明

APP 做了什么：

- **存储**：密钥以明文保存在 APP 私有目录（`/data/data/dev.acuens.otp/files/accounts.txt`），其他 APP 读不到。这和 Google Authenticator 的做法一样，但手机被 root 后就能读出来。
- **权限**：只申请了相机权限，而且只在第一次点"扫描二维码"时才申请。**没有网络权限**，APP 里的任何数据都不能经由它发出去。
- `allowBackup="false"`：不进 adb 备份，也不进云备份。
- **不让敏感内容进入 Java 内存**：密钥和验证码按单个字符交给系统画，所以完整的密钥或验证码从不会变成 Java 字符串；相机画面、解码结果和表单用完即清零。

防不住的情况：手机已被 root 或被攻破、恶意软件拿到了无障碍或 root 权限、别人知道你的手机锁屏密码。

**务必另外保存每个网站的恢复码或原始密钥。** 手机丢了或者 APP 被卸载，这里的数据就没了。

## 局限

- **算法**：支持 SHA1、SHA256、SHA512 三种 TOTP（链接和二维码里写明了算法就会自动用对）。不支持 HOTP（计数器型）和 MD5，导出链接里的这类账户会被跳过，并在提示里计数。
- **手动输入**：手动输入密钥时固定为 SHA1、6 位、30 秒，这是几乎所有网站的设置；参数不同的账户请用扫码或粘贴链接添加。
- **二维码编码**：只认 UTF-8（或纯 ASCII）文本。个别生成器用 Shift_JIS 或 GBK 编码中文原文时，账户名会显示成 `?`，但密钥照样能用，保存前也可以手动改名。按 otpauth 规范做了百分号编码的链接不受影响。
- **扫码**：不支持反色（浅色码、深色底）和镜像的二维码。
- **识别率**：已经在 Android 模拟器的虚拟相机里实测通过，但不同手机的相机差别很大，欢迎反馈真机上的情况。

## 从源码构建

需要：Android SDK（build-tools 和 `android-34` platform）、NDK（正式版用的是 r27）、Java 11+（`apksigner` 和 `keytool` 要用）、bash（Windows 上用 Git Bash 或 MSYS2）、`zip`（或 Python 3）。

```sh
./build.sh              # 生成 build/otp.apk，然后自动做下面的自检
./build.sh install      # 构建后用 adb 安装到手机
./build.sh audit [APK]  # 自检一个 APK（默认 build/otp.apk）
./build.sh test         # 在电脑上跑测试（需要一个 C 编译器：cc、gcc 或 clang）
```

自检不通过就让构建失败，检查的是：APK 里恰好有三种架构的 `libotp.so`、没有任何 dex 代码；每个库只链接 `libandroid`、`liblog`、`libc`、`libm`、`libdl`、`libcamera2ndk`、`libmediandk`、`libjnigraphics`，并保留加固（`-z now`、RELRO、16 KB 页对齐）；唯一的权限是相机；APK 小于 250 KB（256000 字节）。

`./build.sh test` 包括：

- **`test_otp`**：用 RFC 4226、RFC 6238（SHA1/SHA256/SHA512）、RFC 2202、RFC 4231 和 FIPS 180 的官方向量测算法；另外测试链接和导出链接的解析、UTF-8 截断、存储。
- **`test_qr`**：
  - 自带一个二维码编码器，把 40 个版本 × 4 个纠错等级全部编一遍再解出来。
  - 再生成"模拟相机照片"来解码：加旋转、透视、模糊、噪点、明暗不均和污损，最后用 200 组随机组合要求至少 97% 能读出。
  - 核对已知的容量数字，检查纠错分块表。

**交叉验证**：用独立的编码器 [segno](https://pypi.org/project/segno/) 生成二维码，再让本解码器去读，这样能发现"自己编、自己解"测不出来的错误。segno（按哈希锁定版本）只在这里使用，不参与构建：

```sh
python3 -m pip install --require-hashes --no-deps --target build/segno -r test/requirements.txt
python3 -I test/segno_grids.py build/segno build/grids
./build.sh test build/grids/grid_*.txt     # 156 个码，逐个和预期文本比对
```

可选环境变量：`ANDROID_HOME`、`ANDROID_NDK_HOME`、`BUILD_TOOLS`、`JAVA_HOME`、`VERSION_CODE`、`VERSION_NAME`、`OUT_APK`、`ABIS`、`CC`；`SECURE=0` 会关闭防截屏，只用于测试。每一项以及签名相关的设置都写在 `build.sh` 开头。

构建流程（都在 `build.sh` 里）：clang 编译 → `aapt2` 打包清单和资源 → `zip` 放入 .so → `zipalign` → `apksigner` 签名（v1 到 v3 签名方案）→ 自检。

**签名密钥**：本地构建用 `~/.android/debug.keystore` 签名（Windows 上是 `%USERPROFILE%\.android\debug.keystore`），第一次构建时自动生成。**一定要备份**：丢了它，新编译的版本就装不上去，只能先卸载旧版，而卸载会清空所有账户。

## 持续集成与发版

`.github/workflows` 里的工作流不会自动运行：push、pull request、推 tag 都不会触发。`CI`（测试、segno 交叉验证、编译测试 APK 并自检）和 `Release` 都只能手动启动。发版步骤见 [docs/RELEASING.md](docs/RELEASING.md)。

## 文件

| 文件 | 内容 |
| --- | --- |
| `src/main.c` | NativeActivity 入口、事件循环、软件渲染、三个界面、输入、中英文字符串表 |
| `src/otp.c` / `otp.h` | SHA-1/256/512、HMAC、Base32/Base64、TOTP、两种链接的解析、存储；纯 C99，在电脑上也能编译测试 |
| `src/qr.c` / `qr.h` | 二维码解码：自适应二值化、定位角检测、外角拟合透视、逐个追踪校正图案、采样、BCH 格式信息、Reed-Solomon 纠错、数据解析；纯 C99 |
| `src/camera.c` / `camera.h` | NDK Camera2 + AImageReader 取帧，后台线程解码 |
| `src/text.c` / `text.h` | 用系统字体画字（JNI 调 `TextPaint`、`Canvas`，`libjnigraphics` 读像素），带缓存 |
| `src/sys.c` / `sys.h` | 其他 JNI 调用：UTF-8/UTF-16 转换、剪贴板、相机权限、输入框、触感反馈、系统语言、应用锁 |
| `test/` | 电脑端测试、segno 交叉验证及其锁定的依赖版本 |
| `AndroidManifest.xml`、`res/` | 清单、深色主题、矢量图标 |
| `build.sh` | 构建、自检、测试脚本 |
| `.github/workflows/` | `ci.yml` 和 `release.yml`，只能手动启动 |

## 许可证

[MIT](LICENSE)

# 维护者发版手册

本文给维护者用：生成正式签名密钥、配置 GitHub、把代码干净地导出成公开仓库、打 tag 发版。下面的命令都以仓库 `acuens/otp`、密钥别名 `acuens` 为准。

> **两件事一旦发布 v1.0.0 就永久锁定，不能再改**：包名 `dev.acuens.otp` 和正式签名密钥。换了任何一个，用户都无法覆盖更新，只能卸载重装，而卸载会清空所有账户。

## 0. 前提

- Java 11+ 的 `keytool`（JDK 或 JRE 自带）。
- [GitHub CLI](https://cli.github.com/)（`gh`），并已用 `gh auth login` 登录 `acuens` 账号。也可以全部在网页上操作，下文会注明。
- 工作流**只能手动启动**：push、pull request、推 tag 都不会触发任何运行，不会在你不知情时消耗 Actions 时长。每个 job 都设了超时上限（5–20 分钟）。

## 1. 离线生成正式发布密钥（一次性）

在一台可信的电脑上、断网时执行：

```sh
keytool -genkeypair -v -storetype PKCS12 -keystore acuens-release.p12 -alias acuens -keyalg RSA -keysize 4096 -validity 10000 -dname "CN=Acuens"
```

- 会提示输入两次密钥库口令。请用密码管理器生成一个足够长的随机口令（至少 20 位）。口令只在提示框里输入，不要写进命令行，否则会留在 shell 历史里。
- PKCS12 格式的密钥库只有一个口令，所以后面的 `RELEASE_KEYSTORE_PASS` 和 `RELEASE_KEY_PASS` 填同一个值。
- `CN=Acuens` 是证书里唯一的身份信息，不包含个人姓名。证书有效期 10000 天（约 27 年）。

查看证书指纹（第 3 步要用，也要记进密码管理器）：

```sh
keytool -list -v -keystore acuens-release.p12 -alias acuens
```

输出里 `SHA256:` 后面那串 `AB:CD:...` 就是签名证书的 SHA-256 指纹。每个版本的发布说明里都会打印同一个值（小写、不带冒号）。

## 2. 备份密钥：至少两份离线副本

- **丢了密钥**：以后发的新版本无法覆盖安装，所有用户只能卸载重装，账户全部丢失。没有任何补救办法。
- **密钥泄露**：别人可以签出能覆盖安装你的 APP 的"更新"。
- 做法：
  - 把 `acuens-release.p12` 复制到至少两个离线介质（例如两个 U 盘），分开存放在不同地点。
  - 口令和第 1 步的指纹存进密码管理器，**不要**和密钥文件放在一起。
  - 用 `keytool -list -v -keystore <备份里的文件> -alias acuens` 确认每份备份都能用口令打开、指纹一致。
  - 不要把密钥放进任何 git 仓库（`.gitignore` 已经忽略 `*.p12`、`*.jks`、`*.keystore` 等）、网盘或聊天工具。
- 上传到 GitHub（第 3 步）之后，电脑上的工作副本可以删除，只保留离线备份。

## 3. 配置 GitHub Secrets 和变量

发布工作流需要 4 个 Repository secrets 和 1 个 Repository variable。在**密钥文件所在的目录**执行。

把密钥文件转成 Base64 写入 `RELEASE_KEYSTORE_B64`（三选一）：

```sh
# Linux
base64 -w0 acuens-release.p12 | gh secret set RELEASE_KEYSTORE_B64 --repo acuens/otp
# macOS
base64 -i acuens-release.p12 | gh secret set RELEASE_KEYSTORE_B64 --repo acuens/otp
```

```powershell
# Windows PowerShell
[Convert]::ToBase64String([IO.File]::ReadAllBytes("$PWD\acuens-release.p12")) | gh secret set RELEASE_KEYSTORE_B64 --repo acuens/otp
```

其余三个 secret 和一个变量：

```sh
gh secret set RELEASE_KEY_ALIAS --repo acuens/otp --body acuens
gh secret set RELEASE_KEYSTORE_PASS --repo acuens/otp
gh secret set RELEASE_KEY_PASS --repo acuens/otp
gh variable set RELEASE_CERT_SHA256 --repo acuens/otp --body "AB:CD:...（第 1 步得到的完整 SHA256 指纹）"
```

- 两条口令命令会提示 `Paste your secret`，粘贴口令后回车，不会显示也不会进入 shell 历史。两条填同一个口令。
- `RELEASE_CERT_SHA256` 是安全闸门：每次发版都会比对签出来的证书指纹，不一致就失败并删除 APK，防止误换了 secret 导致用户无法更新。不设置这个变量时，正式发版会直接拒绝运行（演练不受影响）。冒号和大小写不影响比对。
- **网页方式**：仓库 Settings → Secrets and variables → Actions，在 Secrets 页添加 4 个 secret，在 Variables 页添加 `RELEASE_CERT_SHA256`。Base64 内容可以这样复制到剪贴板再粘贴：`[Convert]::ToBase64String([IO.File]::ReadAllBytes("$PWD\acuens-release.p12")) | Set-Clipboard`。

工作流如何使用这些值：

- `RELEASE_KEYSTORE_B64` 只在 `build` job 里解码到 runner 临时目录（`$RUNNER_TEMP/release.keystore`，权限 600），构建一结束就由 `if: always()` 步骤用 `shred -u` 销毁，构建失败也照样销毁。
- 口令只通过环境变量交给 `build.sh`，`build.sh` 再用 `--ks-pass env:…` 交给 `apksigner`，不出现在任何命令行参数里。GitHub 会在日志里把 secret 的值打码。
- `build.sh` 在 `RELEASE_MODE=1` 下会拒绝：缺少密钥文件、任何一项为空、调试别名 `androiddebugkey`、调试口令 `android`、`SECURE=0`，并且绝不自动生成新密钥。
- 测试、交叉验证跑在只读的 `ci` job 里，拿不到 secret；负责创建 Release 的 `publish` job 有写权限，但拿不到密钥。

**可选加固**：工作流的 `build` job 使用名为 `release` 的 environment（第一次运行时 GitHub 会自动创建，没有任何限制）。在 Settings → Environments → release 中可以：

- 添加 Required reviewers（填你自己）：每次发版都要你在网页上点批准，签名步骤才会开始。
- 把上面 4 个 secret 移到这个 environment 里（并删除同名的 Repository secrets），这样只有这个 job 能读到它们。
- Deployment branches and tags 选择 Selected，添加 tag 规则 `v*` 和分支 `main`（保留 `main` 是为了能在 main 上演练）。

## 4. 干净导出成公开仓库（不带任何旧 Git 历史）

公开仓库必须从一个全新的初始提交开始，**绝不能推送原有私有仓库的 `.git`**（里面有旧的作者名、邮箱和全部历史）。在原仓库根目录用 bash（Windows 上用 Git Bash）执行：

```sh
OUT=../acuens-otp    # 新目录，必须还不存在
mkdir "$OUT"
# 只复制受 git 管理的文件和未被忽略的新文件；build/、密钥、.git 都不会被复制
git ls-files -z --cached --others --exclude-standard | xargs -0 cp --parents -t "$OUT"
cd "$OUT"
git init -b main
git config user.name Acuens
git config user.email 367625276+acuens@users.noreply.github.com
git add -A
git update-index --chmod=+x build.sh
TZ=UTC git commit -m "otp: a TOTP authenticator for Android in plain C"
```

`user.name` 和 `user.email` 只写进这个仓库的配置，不影响电脑上其他仓库。邮箱是 GitHub 为 `acuens` 账号提供的 noreply 地址，可以在 GitHub 的 Settings → Emails 中核对。

推送前检查：

```sh
git log --format='%h | %an <%ae> | %cn <%ce> | %ad'   # 只有 1 个提交，作者和提交者都是 Acuens
git ls-files -s build.sh                              # 模式必须是 100755，否则 CI 无法执行
git remote -v                                         # 此时应为空
git ls-files | grep -iE '\.(keystore|jks|p12|pem|key)$'  # 必须没有输出
```

另外用你自己的用户名、本机路径、旧仓库名和旧包名逐一做一次 `git grep -i`，确认都没有结果。

在 GitHub 上用 `acuens` 账号新建**空的**公开仓库 `otp`（不要勾选添加 README、LICENSE 或 .gitignore），然后：

```sh
git remote add origin https://github.com/acuens/otp.git
git push -u origin main
```

推送不会触发任何工作流。之后的开发直接在这个新仓库里进行，原私有仓库可以归档。

## 5. 发版

**版本号规则**：tag 必须是 `vMAJOR.MINOR.PATCH`，不带前导零，MINOR 和 PATCH 在 0–99 之间。`VERSION_CODE = MAJOR*10000 + MINOR*100 + PATCH`，例如 `v1.0.0` → 10000、`v1.2.3` → 10203，这样新版本的 code 一定更大。已发布的 tag 不要删除或移动。

**第一次发版前，先演练一次**（默认就是演练：跑全部测试、用正式密钥签名并自检，但不生成证明、不创建 Release）：

```sh
gh workflow run release.yml --repo acuens/otp --ref main
gh run list --repo acuens/otp --workflow release.yml --limit 1
```

在 Actions 页面打开这次运行，`build` job 的 Summary 会显示将要写进发布说明的内容，核对证书指纹是否就是第 1 步那个。

**正式发版**：

```sh
git tag v1.0.0 && git push origin v1.0.0
gh workflow run release.yml --repo acuens/otp --ref v1.0.0 -f dry_run=false
```

网页方式：Actions → Release → Run workflow，"Use workflow from" 选 tag `v1.0.0`，取消勾选 Dry run，点 Run workflow。

运行顺序：`version`（检查 tag 并计算版本号）→ `ci`（全部测试 + segno 156 组交叉验证 + 测试 APK 自检）→ `build`（正式签名 + 自检 + 指纹比对）→ `publish`（生成构建溯源证明并创建 Release，上传 `otp-v1.0.0.apk` 和 `SHA256SUMS.txt`）。任何一步失败，后面的步骤都不会运行。正式发版不在 tag 上启动会直接报错。

**发版后自查**：

```sh
gh release download v1.0.0 --repo acuens/otp --dir /tmp/otp-check && cd /tmp/otp-check
sha256sum -c SHA256SUMS.txt
gh attestation verify otp-v1.0.0.apk --repo acuens/otp
```

最好再在真机上覆盖安装一次上一个版本，确认更新正常、账户还在。

**单独跑 CI**（例如合并别人的改动之前）：

```sh
gh workflow run ci.yml --repo acuens/otp --ref main
```

## 6. Actions 时长

- 所有工作流只在手动启动时运行。粗略估计：一次 CI 约 3–5 分钟；一次发版是 4 个 job，合计约 6–10 分钟。
- Android SDK 用的是 runner 预装的 NDK 27.3.13750724、build-tools 34.0.0、`android-34`，不需要下载；只有 runner 镜像以后不再预装这些版本时才会安装。
- 按 GitHub 目前的计费规则，公开仓库使用 GitHub 托管的标准 runner 不消耗免费额度；私有仓库会按分钟计费，每个 job 不足 1 分钟按 1 分钟算。以 GitHub 官方计费说明为准。

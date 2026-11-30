# 发布正品防护（离线可验证）方案

> 目标：源代码公开后无法阻止别人编译，但要让用户能**离线区分官方构建与冒牌程序**。
> 核心不是"藏代码"，而是"官方二进制有可验证的身份"。

## 1. 威胁模型

| 威胁 | 离线对策 |
|---|---|
| 别人用公开源码加木马重新编译，冒充官方发给用户 | 官方构建加 **Authenticode 数字签名**；用户核对签名/指纹 |
| 用户从第三方网盘/群下载到假安装包 | 官方发布页公布 **SHA256 + 签名指纹**；用离线脚本核对 |
| 攻击者改官方更新包 | 更新器先校验 SHA256；下载的安装包再验 Authenticode 后执行 |
| 仓库被投毒/伪造 release | 签名 Git tag/commit；保护分支；release 仅由受保护流程产出 |
| 用户看不出官方渠道 | 程序"关于"页显示**构建指纹**；文档/官网只指向官方仓库与发布页 |

> 公开源码仓库本身无法防"照抄编译"，以上措施防的是**冒充官方身份**。

## 2. 推荐方案（按优先级）

### 2.1 主方案：Authenticode 代码签名（Windows 原生、离线可验证）

- 购买 **OV/EV 代码签名证书**（EV 对 SmartScreen 信誉更好）；开源项目可申请
  **SignPath Foundation** 等免费签名服务（服务侧保管私钥，验证仍可离线）。
- 私钥**永远离线**：USB Token / HSM / 完全断网机器；绝不进 Git、CI 变量、聊天记录。
- 每次发布用 `scripts/release/sign_release.ps1` 签：
  - `SlimeFinder.exe`
  - 安装包/自解压包（安装器 exe）
  - 其他需要独立分发的 exe/dll
- **时间戳**（可选但建议）：签名时联网 `-TimestampUrl http://timestamp.digicert.com`；
  之后验证不需要网络（根证书/CRL 已缓存）。
- 用户离线验证：`scripts/release/verify_authenticity.ps1`，核对
  `Status=Valid`、签发者 Subject、证书 Thumbprint 与发布页公布值一致。

```powershell
# 发布机（有证书私钥/Token）
powershell -ExecutionPolicy Bypass -File scripts\release\sign_release.ps1 `
  -Files dist\SlimeFinder\SlimeFinder.exe,dist\SlimeFinder-Setup-<ver>.exe `
  -Thumbprint <证书指纹> -TimestampUrl http://timestamp.digicert.com `
  -OutInfo dist\SIGNING_INFO-<ver>.txt

# 用户机器（离线）
powershell -ExecutionPolicy Bypass -File scripts\release\verify_authenticity.ps1 `
  -Path dist -Sha256File dist\SHA256SUMS-<ver>.txt `
  -TrustFile scripts\release\release_trust.json
```

### 2.2 备用：GPG/minisign 离线签名（无证书时）

- 维护者**离线机器**生成 Ed25519 密钥（GPG 或 minisign），私钥永不联网。
- 发布时对 `SHA256SUMS-<ver>.txt`/zip 做 detached 签名，公钥指纹写进 README、发布页、
  签名 Git tag 三处（独立渠道，防单点被改）。
- 用户离线用内置/脚本校验；缺点：普通用户操作门槛高于 Authenticode。

### 2.3 源码来源可信

- `git tag -s` 签发布 tag，`git log --show-signature` 可离线核对；
- 仓库开 2FA、保护主分支、限制 release 发布权限；
- CI 不持有私钥；release 由维护者本机或受保护 workflow 产出；
- 发布说明附：commit hash、tag 签名、构建时间、SHA256SUMS、签名指纹。

### 2.4 程序内自证（辅助）

- "关于"页已显示**当前 exe 的 SHA256 构建指纹**（v3.15.x）；
- 发布页公布同一指纹；用户比对不一致即非官方构建；
- 可进一步在启动时用 WinVerifyTrust 校验自身签名（后续增强）——只能提高门槛，
  不能替代用户从官方渠道获取指纹。

### 2.5 更新链

- 更新器已按 release 的 `SHA256SUMS` 校验下载包（v3.x 已实现）；
- 建议追加：执行安装器前做 Authenticode 校验 + 签发者指纹 pin（代码内置发布公钥/指纹）；
- 更新清单本身用签名 tag/签名文件保护，避免被镜像篡改。

### 2.6 品牌与举报

- 固定官方仓库/发布页/网盘渠道，README、关于页、教程都只指向这些地址；
- 程序名/图标可考虑商标注册（离线措施之外的法律手段）；
- 在发布页提供"发现冒牌程序"的举报入口，说明如何核对指纹；
- 网盘分发时同时提供 SHA256SUMS 和指纹，不单独放 exe。

## 3. 离线验证的边界

- Authenticode 验证可能因**根证书/CRL 未缓存**而失败，这是环境问题不是签名无效；
  可在联网一次后离线验证，或使用 `signtool verify /pa /all` 并预置信任链。
- 自签名证书：免费、可离线，但用户必须从**官方渠道**取得指纹并手动信任；
  防不了"用户从不核对"的情况。
- 冒牌程序也可以签自己的证书，所以必须核对**签发者 Subject/Thumbprint**，
  不能只看"已签名"。
- 程序内显示的指纹可被补丁伪造，最终以官方发布页/仓库公布值为准。

## 4. 本项目落地清单

- [x] 发布产物 SHA256SUMS（`package_release.ps1` 已生成）
- [x] 更新器下载包 SHA256 校验（UpdateDialog）
- [x] 离线验签脚本 `scripts/release/verify_authenticity.ps1`
- [x] 离线签名脚本 `scripts/release/sign_release.ps1`
- [x] 信任模板 `scripts/release/release_trust.example.json`
- [x] 关于页显示 exe SHA256 构建指纹
- [ ] 申请正式代码签名证书 / SignPath（需维护者身份与付费/资质）
- [ ] 发布流程接入签名 + 发布页公布指纹
- [ ] 可选：启动时 WinVerifyTrust 自检 + 更新安装包验签

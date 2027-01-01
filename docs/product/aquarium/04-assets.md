# Aquarium素材包 v1：统一数据格式，允许可选扩展

> **设计存档说明**：本文档描述第二期自定义图片素材包与 RTC 分发的拟议规范（当前尚未实现）。现行可执行的本地纯数据场景制作与导入导出工具为 `tools/aquarium.py`，用法见[2.x 一对一首版实现与本地运行](11-local-mvp.md#本地操作)。

这是拟议官方可复用规范，不是仓库已有能力。已确认第一期仅内置基础包，第二期才开放图片包安装和RTC资源分发；第一期不启动bulk传输/cache写入服务。基础核心和版本化扩展兼顾，客户端只解释已知能力。包可以内置编译，也可以由社区独立贡献；GitHub Discussions是人的分享/评审入口，不意味着设备每次访问GitHub下载资源。

## 1. 两种交付物

**源码包**：`manifest.source.json + PNG/SVG等创作源文件 + 场景JSON + license/attribution + preview + 构建配置`。开发工具中预转码、缩放、裁图、检查动画帧、计算hash、生成预算报告。SVG/压缩工具只在开发期运行，设备默认不解析SVG、不接受任意压缩归档。

**设备运行包**：`manifest.json + 内容寻址资源blobs + 场景/图集元数据`。固定规范不绑定LVGL内存结构ABI，不传C指针/结构体原始字节；渲染adapter生成对应LVGL 8/9对象。可以输出C常量内置，也可以放受控只读资源分区/有界cache。场景包不是应用二进制，不能偷偷带动态库/脚本。其他项目按同schema和格式读取，可不使用小钛SDK。

```text
org.example.reef/
  source/manifest.source.json
  source/art/fish.png
  source/art/seaweed.svg
  LICENSE
  ATTRIBUTION.md
  preview.png
  dist/rgb565a8-v1/manifest.json
  dist/rgb565a8-v1/blobs/<sha256>.bin
  validation-report.json
```

## 2. manifest核心

必需：`schemaVersion=1, packageId`（反向域名，≤96B）、`version`（SemVer）、`license`（SPDX或明确license-file）、`capabilities.required/optional`、`logicalCanvas`、`resources[]`、`scene`。推荐作者、attribution、来源链接仅作为不可执行展示元数据（设备不自动跟随），`extensions`允许版本化命名空间。

每资源：`assetId, sha256, byteLength, decodedBytes, format, width,height,stride,required`；sha256针对确切传输blob，64位小写hex；format必须白名单。动画图集含frames（矩形x/y/w/h和durationMs），帧必须在图集内，无整数溢出；duration≥50ms，初始每动画≤16帧。scene元素含id/type/assetId或标准primitive、量化xq/yq、scale/rotation/z、可选palette；最多32元素。逻辑坐标与显示分辨率分离，不允许包直接写屏幕驱动参数。

v1最低格式：`rgb565le`（2B/pixel）及`rgb565le+a8`（RGB平面随后alpha平面，3B/pixel）、`a4`（单色alpha，每byte高4bit为左像素，逐行按stride填充）。byte order和stride固定；不照搬LVGL private header。设备端原始格式最易限制；PNG可作为后续能力，必须支持尺寸/解码预算并通过畸形图片测试。高配可加RLE等受限压缩，每个格式声明解码后上限，不因为文件小就放行。

最小档：包≤64KiB、单资源≤16KiB、解码cache≤32KiB；推荐：包≤256KiB、单资源≤64KiB、尺寸≤256×256且受decodedBytes限制、cache≤256KiB；高配实验：包≤1MiB、单资源≤256KiB、尺寸≤512×512、cache≤1MiB。单资源同时受尺寸、字节、工作集、cache预算约束（例如256²×3=192KiB，推荐单资源64KiB上限下仍不能放行）。manifest≤8KiB、资源≤32个；实际双方协商可更低。源码包可更大，由开发工具生成不同档位的运行包。

`packageContentHash`可由规范化manifest（排除自身hash字段）+按assetId排序的blob hash构成；实现需固定UTF-8规范化算法及测试向量。MVP先直接对**已序列化manifest的确切字节**取SHA-256在外部索引中引用，避免自引用与JSON重序造成歧义。示例目录中真实hash为小型二进制fixture计算，不是假装正式美术包；原始fixture体积128B，仅用于格式复现。

## 3. 未知扩展与安全

`extensions`每项带`namespace, version, required, data`；未知optional跳过，缺required拒绝/提示不支持，不尝试动态下载解释器。自定义颜色、海藻摆动幅度、开发者自己的数据允许存在；只有已编译白名单组件处理对应namespace。参数式动画仅预置`bob/sway/swim`等固定算法+有界参数，不是代码表达式或eval。

资源只按hash索引，不含设备文件系统路径；拒绝`..`、绝对路径、软链、外链URL、重复ID、错hash、错大小/stride、帧越界、解压炸弹。开发期解压社区包也检查总大小、数量、路径；设备端直接接收独立blob、不接收zip。hash不提供发布者认证，社区素材需license、review与本机明确安装选择；资源只能写cache分区，不能写固件/凭据/NVS任意区域。

## 4. 经RTC分发图片：可以，但需路由与配额

图片是有限二进制载荷，可经SDK数据能力传递；**peer同连接载荷可复用SDK接口但实际大小/丢包/并行仍待验证，Room是否把数据发给其他成员也需单独验证**。在具备该通用路由后流程如下：

1. 房主广播当前`packageId/version/manifestHash`；访客先查固件内置和本地hash cache。
2. 缺manifest才请求；校验manifest长度/schema/能力/预算后回复`ASSET_NEED`（缺哪些hash/offset区间）。hash命中不再传。
3. 房主仅发送被当前scene引用的资源。`ASSET_BEGIN`声明transferId/hash/总字节，接收方先做额度预留；`ASSET_CHUNK`带offset/length/校验；`ASSET_ACK`带连续区间和少量missing ranges；`ASSET_END`做全blob SHA-256。
4. 分块候选binary payload≤512B、窗口4块；精确最大网络消息要扣信封/编码开销。如果走JSON+base64，512B变684B再加header，必须检查总≤1024B，必要时改256B块；建议二进制受限帧避免4/3开销。offset/length为无符号整数且检查offset+length≤total，拒绝重叠内容不一致。
5. 每peer同时1个transfer；推荐总重组RAM≤8KiB、manifest/snapshot各≤8KiB，blob大块写受控flash/文件cache而非整包放RAM；写flash与PSRAM/cache限制必须在目标SDK上调度验证。没有安全存储/足够cache则声明不支持自定义图片，使用占位。
6. 窗口ACK、缺块重传≤3次、无进展5秒暂停；断点以hash+已校验块位图保留，重连后重新声明；每块完整性检查后再标有效，完成SHA-256后原子提交。中断未完成blob不能当图片解码。
7. bulk限流见技术预算；控制与语音拥塞时暂停；同一hash请求合并，可定向给缺失者，广播时命中者不解码。缓存LRU只淘汰非当前固定资源；不写放大式每chunk NVS键。cache总额、单会话接收额度、每日写入策略由产品预设并测flash寿命。
8. 缺可选海藻/装饰时用标准占位/省略；必需资源若无可用基础替代，则在加载确认前拒绝场景，而非显示错误内存。网络恢复可继续，不逐帧发图，不靠屏幕视频传鱼缸。

## 5. 开发者贡献与一键构建体验

1. 复制最小模板，填packageId/version/license和required/optional能力，提交源码包与预览；可独立仓库，不强制把所有社区包塞固件仓。
2. 开发期工具验证schema、安全限制，预转码为最小/推荐档，输出字节、解码峰值和兼容板型声明；锁定工具版本、源文件hash、运行blob hash，不能用“支持S3”替代实测。
3. 在GitHub Discussions分享版本、来源、license、预览、预算、测试板型和源码/发布包链接；用户在开发期选择固定版本/hash。Discussions只是发现入口，不自动建立信任，设备不会把帖子内容当命令。
4. 项目catalog收录已review条目；构建profile选择应用及包，解析依赖/能力失败就构建期报错；生成registry和SBOM/版权清单。终端用户只选产品功能与素材风格，不填协议号。
5. PR只包含该app/包与必要最小接口，附host回放、坏包/超量回放、相关板构建及实板记录；没选该app的原固件做体积/服务裁剪验证。此为将来贡献流程，本次未创建PR。

### 设计存档：未实现打包工具提案

以下工具入口属于第二期自定义素材包设计存档，**当前仓库尚未实现**（请勿当作现行命令运行）：

- 拟议工具：`tools/apps/pack_assets.py`（按最小/推荐档预转码并校验素材包），配合[技术方案设计存档](02-technical.md#设计存档未来通用应用装配与目录提案未实现)中的单入口装配参数使用。
- 现行可执行替代：使用 `python3 tools/aquarium.py init/import/export/author` 管理 `scene.v1.json` 与 `AQS1` 场景数据（详见[本地操作](11-local-mvp.md#本地操作)）。

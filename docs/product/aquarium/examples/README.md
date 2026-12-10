# 设计示例（不是已实现API）

hello.json、snapshot.json、feed.json分别为协商、快照和投喂意图。网络传输使用紧凑编码；超单包限额的snapshot/manifest须分块。

`asset-manifest.json` 说明 CC0 微型原始像素样例，`asset-index.json` 记录清单字节的 SHA-256。像素样例保存在原设计资料中。 `app-manifest.json` 展示拟议的构建装配，引用的 C 源文件属于未来目录。

asset-manifest.schema.json和snapshot.schema.json是设计草案的结构约束；snapshot固定多人产品上限4/3，并约束peer-call本次会话2/1。tier字节总额、UTF-8字节长度、递归深度、扩展data总大小、唯一ID、stride/尺寸/decodedBytes关系、帧边界、hash与许可有效性还必须由运行时/打包器做语义校验；不能只通过JSON Schema就信任输入。

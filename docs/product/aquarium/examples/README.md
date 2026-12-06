# 设计示例（不是已实现API）

hello.json、snapshot.json、feed.json分别为协商、快照和投喂意图。网络传输使用紧凑编码；超单包限额的snapshot/manifest须分块。

asset-manifest.json及blobs/是CC0微型原始像素格式fixture，不是正式美术；asset-index.json对manifest确切字节取SHA-256。app-manifest.json展示拟议构建装配，引用的C源文件是未来目录，不存在可运行应用。

asset-manifest.schema.json和snapshot.schema.json是设计草案的结构约束；snapshot固定多人产品上限4/3，并约束peer-call本次会话2/1。tier字节总额、UTF-8字节长度、递归深度、扩展data总大小、唯一ID、stride/尺寸/decodedBytes关系、帧边界、hash与许可有效性还必须由运行时/打包器做语义校验；不能只通过JSON Schema就信任输入。

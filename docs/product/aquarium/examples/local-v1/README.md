# 本地首版共享场景

本目录示例对应已实现的严格 JSON/AQS1 编解码器；上层 `asset-manifest.json` 等仍是未来图片包方案，不能交给当前工具导入。

`scene.v1.json` 只包含基础元素与鱼的轮廓数据，不允许代码、脚本、任意 URL 或路径。schemaVersion 变化需显式迁移，不静默忽略未知字段。运行格式、大小、坐标及渲染边界见 [当前首版说明](../../11-local-mvp.md)。

贡献者先修改 JSON，运行 `python3 tools/aquarium.py import ... --output 新文件.aqs` 验证，再 export 到另一新路径核对；用户手动选择导入自己的本地场景。访客到访使用临时显示，绝不隐式安装房主的素材或修改自己的文件。图片包和社区 GitHub 分享流程留待第二期，本轮不上传任何内容。

# 产品清单

每个产品只维护一份 `products/<id>/product.json`，不因设备、平台或资源级别不同而复制。现有两个产品：

- [伴侣](companion/product.json)：语音对话和通话必需，视频通话按能力加入。六个构建目标共用这份清单。
- [门铃](doorbell/product.json)：首页是门铃，通话必需，其余媒体能力按需选配。

清单描述应用、首页、必需与可选功能、交互偏好、仲裁策略和插件。生成器从另行提供的硬件清单取得级别和能力。必需项缺失时停止；不支持的可选项自动裁剪，不写回产品。交互可降级为按键或无屏，最低级别不带插件。

修改后运行 `python tools/generate_3_0_config.py --all`，再运行 `python tools/generate_3_0_config.py --all --check` 和 `python tools/check_3_0_boundaries.py`。详见 [PRD v2.1 第 8 节](../docs/framework/architecture/prd-framework-architecture.md) 与 [product-ui](../skills/product-ui/SKILL.md)。旧配置职责说明仅供历史参考。

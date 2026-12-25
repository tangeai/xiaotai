# 许可与来源

根目录 MIT 许可证适用于本项目中贡献者有权许可的应用代码与文档。下表列出第三方内容及取得方式。文件中的原版权声明随源代码保留。

| 内容 | 来源、版本及适用条款 |
|---|---|
| Linux 设备参考实现与本项目的集成修改 | [探鸽参考项目](https://github.com/tangeai/tirtc-server-example/tree/546c6d7e5045af1840859fc9bdf385166ab2fe53/thing-connect/device-sim/device-sim-c)，保留 [MIT](third_party/device-core-MIT.txt) 与[上游声明](third_party/device-core-NOTICES.md) |
| UI 表情、参考界面、中文和图标字体 | [来源及许可证](../../../app/status_panel/companion/third_party/ui-notices.md)。Noto Sans SC、用到的 Montserrat 和 Font Awesome 字体遵守 SIL OFL。生成字体也保留相应条款 |
| LVGL | v8.3.11，准备脚本按[固定源文件清单](third_party/lvgl-sources.json)获取依赖，上游保留各组件及内嵌字体的许可 |
| 公共 CA 证书集 | 使用 curl 提供的信任库，附[来源](config/trust/provenance.json)及 [MPL 2.0 全文](https://www.mozilla.org/media/MPL/2.0/index.815ca599c9df.txt)，二者在打包时从上游获取并按固定摘要核验 |
| Opus、Mosquitto、libjpeg-turbo | 依赖脚本从上游下载指定版本并校验，分别保留上游版权和许可证。分发打包后的动态库需核对实际启用的组件 |
| 可选唤醒前处理与推理运行库 | [Voicute 来源与 MIT](../../../core/media/sense/third_party/voicute-kws/README.txt)、[TFLite Micro 等运行库及版本](third_party/kws-runtime-sources.txt)。按[登记配对](tools/wake_profiles.json)使用仓库内 Voice R2 或自行取得有授权的外置原版。授权范围须包含预定用途 |
| 可选跌倒筛查的人体模型和 RKNN | 参考[幸狐 RKNN 示例的固定版本](https://github.com/LuckfoxTECH/luckfox_pico_rknn_example/tree/16ef54a2ad56211287d6064d5a5cd52570f50746/example/luckfox_pico_yolov5)。开发者自行取得有权使用的模型、头文件和板端运行库，按原权利人的条款使用或分发。参考模型单独装板 |
| 幸狐、瑞芯微及 TiRTC 依赖 | 从原发布渠道获取板级 SDK、媒体与音频库、IoT C SDK。头文件、预编译库、固件及在线服务按原渠道条款使用。参见[幸狐 SDK](https://github.com/LuckfoxTECH/luckfox-pico)、[TiRTC 下载](https://docs.tange.ai/products/tirtc/download.html)及[探鸽第三方声明](https://github.com/tangeai/tirtc-server-example/blob/main/THIRD_PARTY_NOTICES.md) |

构建生成的设备包包含静态链接的 TiRTC 代码，以及从板级 SDK 收集的动态库和 VQE 配置。分发设备包或整机镜像前，应按实际打包内容核对再分发授权。开发者自建的模型、标识、录音和设备凭据由各自的权利人管理。

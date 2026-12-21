# ESP MQTT 独立测试镜像

只在明确允许覆盖固件的独立测试板上使用。此工程使用默认分区表，与产品工程不同。
不接生产服务，无 Wi-Fi 凭据。启动后在 127.0.0.1:18883 创建单连接 MQTT 3.1.1
测试代理，限制报文长度小于 128 字节，只处理本测试所用的 CONNECT、PUBLISH 和 DISCONNECT。
故障注入仅链接到本镜像。

## 构建与核对

激活 ESP-IDF 6.1 或 6.1.1，在仓库根目录执行以下命令。建议在临时源码副本中
分别构建，避免版本之间共享 sdkconfig 和构建缓存。

```sh
d=port/esp-idf/tests/mqtt_target
IDF_TARGET=esp32s3 idf.py -C "$d" -B /tmp/mqtt-target build
python3 "$d/verify.py" "$d/managed_components/espressif__mqtt" /tmp/mqtt-target/mqtt_target.map
```

对产品工程也可以传入其实际 managed_components/espressif__mqtt 和最终 map。
脚本验证默认 outbox 归档、原生任务到过期检查包装函数的引用、共享停止实现、
版本与配置负测。禁止用自定义 outbox 或关闭锁。配置阶段验证组件和构建脚本，
应用 ELF 链接后、打包前由构建自动执行 `mqtt_link.py`。发布入口、默认 outbox
及调用方必须与已核定的归档对象一致，缺少 map、符号地址或交叉引用都会阻断构建。
`verify.py` 另做四项错误提供方负测。

1.1.0 的 `mqtt_client.c` 第 2606–2613 和 2723–2741 行在取号与入队前检查容量。
仅有限额且使用发件箱的路径（NOW QoS 1、QUEUED QoS 0/1）将已证明的 -2
映射为 NO_MEM。NOW QoS 0、不限额或未核验的 -2，以及 -1 与其他负码均为 FAIL。

## 实板步骤

在专用测试板按其维护流程安装镜像，复位并记录串口。无需外部代理或按键。
代理由 probe.c 的原子开关驱动。refuse 发送返回码 5，drop 关闭当前连接，
acknowledge 控制是否按收到的包号发送 PUBACK。每次更改前后检查 accepts、packets
和回调计数。测试端在写入准入后的状态查询处阻塞写任务，另可阻塞停止、注入停止失败和传输创建失败。
两个发布入口均直接调用 SDK。测试把端口限额设为 10 字节，仅在原生初始化时将其缩小到
1 字节。主题 p、载荷 xx 的完整包为 7 或 9 字节，通过本地检查，原生容量检查拒绝。
核对输出包号、满箱计数、成功计数、待发字节和代理收包、确认计数，等待后再次检查。
另用不限额和 128 字节发送缓冲区提交 256 字节主题，触发原生组包失败。
未核验负值只在解码器注入，不能作为实际线包证据。真实网络中途断开还要用断链抓包复核。

| host 向量 | 目标机步骤及判据 |
| --- | --- |
| options | 两种入口测试 0、1、INT32_MAX 和两个越界值，短结构及未知模式清空输出 |
| offline | 拒绝首次连接后恢复代理，DISABLED 三个周期无重拨，AUTO 重拨。丢弃 PUBACK 后断开，跨三个周期并超过默认 30 秒过期时间，待发字节保持不变，停止清零 |
| publish_matrix | NOW 和 QUEUED 各测 QoS 0/1，错误主题、离线、占箱路径超额均检查零包号，实际容量拒绝和组包失败、解码器注入 -1/-2/-3，恢复后按实际 PUBACK 检查包号 |
| mailbox、blocked_callback、blocked_write | STARTING 和 STOPPING 拒绝 wake，离线再唤醒，回调内重入，阻塞时合并，写、停止和回调分别放行，两个等待者共享结果 |
| retry、sync_retry、reuse_address | 传输初始化失败、停止失败隔离、安全同步重试、旧票及跨实例拒绝。确定性复用同一地址、失败通知后等待者未退出及队列满仍由 host 控制 |
| stale_ack | 阻塞 owner，代理确认旧包且原生箱清空，再申请停止、释放回调并重启，旧确认不能交付。强制同号由 host 控制 |
| 分配计数 | 同步和异步各预热一次再各十轮，逐轮等待 2×TCP_MSL 加 2 秒，内部空闲总量相等、最大块不得缩小 |

默认 MSL 下约需 46 分钟。保留每轮 free、largest、min 和 cleanup_stack_free
（字节）。共享执行器为 4096 字节，原生 stop 返回处的剩余栈低水位用于估算峰值，
还需在目标板复核 TLS 写入、断链与日志压力路径。出现 FAIL 行号、栈溢出或中途
复位均应保留日志。仅串口完整输出 mqtt_target PASS 才算本镜像自检通过。

# 无屏单键交互

在同一 UI 任务中将 `headless_key_t` 清零一次，按单调开机时间调用 `headless_key_poll`。传入产品交互策略与借用的输入回调表。前 3 秒不轮询。去抖与首个有效采样时已按住的重新武装由输入驱动负责。空闲时也应定期轮询，让单击窗口到期。

`voice-companion` 按两次松开计时，间隔不超过 320 ms 算双击。若在窗口内再次按下，按住期间不触发前一个单击。若窗口过期后的首次轮询恰好收到新按下，先交付原单击，再跟踪新按键。按住达到 700 ms 会取消候选动作。来电时单击接听，双击拒接。拨号或通话时单击结束。其余时间单击开始或结束 AI 对话。通话中双击无动作。

空闲与 AI 对话中的双击均由产品显式绑定 `call_first_wechat`。只请求微信列表中的第一位语音目标，不回退到设备。手势期间名单或绑定代次变化会取消本次外呼。离线、未加载名单或无拨号权限时不发起呼叫。

AI 对话中没有微信目标时保持对话。空闲时只有业务层确认完整名单中没有微信目标，才发布扫码授权引导状态。该状态本身不会播放语音，播放还需要提示音资源和接入支持。

`wake` 只接收已确认的“小钛小钛”唤醒事件。只有空闲且麦克风未静音时才请求启动 AI。每个动作都要核对当前快照与权限，成功入队后由业务层复核并执行。

## 主机测试

共享主机回归会自动执行 `headless_key`。可在仓库根目录运行 `python3 tools/run_3_0_host_tests.py -R '^headless_key$'` 单独复验，也可以使用以下独立构建命令。默认启用 ASan 和 UBSan，普通构建可在另一个构建目录配置 `-DXIAOTAI_HOST_SANITIZE=OFF`。

```sh
cmake -S app/headless_key/tests -B build/headless-key
cmake --build build/headless-key
ASAN_OPTIONS=detect_leaks=1 ctest --test-dir build/headless-key --output-on-failure
```

主机使用真实产品清单生成策略，模拟输入、业务快照和动作队列。测试不覆盖整机装配、语音识别或物理按键。

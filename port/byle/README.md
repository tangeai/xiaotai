<!-- SPDX-License-Identifier: MIT -->
# 百里 JL701N / BR28 开发基线

在 Windows x64 上先验证两件事。百里编译器能否编译 3.0 的系统、时钟和 KV 头文件，以及 Build 31 的九份补丁能否在固定 SDK 上重复应用。这里不链接固件，不接触下载器。

按 [ADR 0002](../../docs/adr/0002-byle-jl701n-platform.md) 约定，平台实现归 `port/byle/`，共享工程归 `firmware/byle/app/`。本步骤不注册板卡或声明可用的平台能力。

## 取得并核对工具

使用 Git Bash、Git for Windows 2.45.2 和 Python 3.11 以上版本。下文从 3.0 仓库根目录执行，在仓库外新建工作目录。SDK 和工具链需要从厂商取得，可能需要百里开发者账号。

| 来源 | 锁定对象 | SHA-256 |
|---|---|---|
| [百里开发平台](https://www.byle-tech.com/platform) | Windows x64 安装包 `ByleStudio Setup 1.1.15.exe` | `ad48fc99fcef9dc23a81de6bea57d0efe43ca73be9427cf8b76d1b8f42bc09b3` |
| 上述安装包内的 pi32 工具链 | `pi32/bin/clang.exe` 4.0.1，目标 `pi32v2`，CPU `r3` | `08499e083b797f6652122a1e76bac7195bc112e74073525c1cb0e12f68929ec6` |
| [百里 AI Audio UI SDK](https://git.byle-account.cn/byle/byle_ai_audio_ui_sdk.git) | `e7d78bb0431444f1da1151e53ecac5590b4d6460` 的未压缩 Git TAR 归档 | `d19d2e98fe73668807b43f732b7133dd21453cc32fbb831a986623bf7f469fe1` |

这些摘要来自本次基线实测。SDK 通过 Git 交付，归档按下文命令生成。安装包摘要只适用于表中版本，厂商下载页可能更新。若旧版不可用，向厂商取得同版安装包。校验失败时停止，不沿用其他版本。

将官方安装包放在仓库外，设置 `BYLE_INSTALLER` 为它在 Git Bash 中的路径。校验后按安装向导完成安装。

```bash
set -euo pipefail
: "${BYLE_INSTALLER:?set BYLE_INSTALLER to the ByleStudio 1.1.15 installer}"
printf '%s  %s\n' ad48fc99fcef9dc23a81de6bea57d0efe43ca73be9427cf8b76d1b8f42bc09b3 "$BYLE_INSTALLER" | sha256sum -c -
"$BYLE_INSTALLER"
```

将 `BYLE_PI32_DIR` 设为安装目录下的 `pi32` 目录。验证编译器和三个待实现的端口符号。

```bash
set -euo pipefail
: "${BYLE_PI32_DIR:?set BYLE_PI32_DIR to the installed pi32 directory}"
tc="$(cygpath -u "$BYLE_PI32_DIR")"
printf '%s  %s\n' 08499e083b797f6652122a1e76bac7195bc112e74073525c1cb0e12f68929ec6 "$tc/bin/clang.exe" | sha256sum -c -
"$tc/bin/clang.exe" --version
work="$(mktemp -d ../byle-baseline.XXXXXXXX)"
"$tc/bin/clang.exe" -target pi32v2 -mcpu=r3 -integrated-as -std=c11 -Oz -Werror \
  -isystem "$tc/pi32v2-include" -I port/include -c port/byle/tests/abi_probe.c -o "$work/abi_probe.o"
"$tc/bin/llvm-objdump.exe" -h "$work/abi_probe.o"
"$tc/bin/llvm-nm.exe" -u "$work/abi_probe.o"
```

目标格式应为 `ELF32-pi32v2`。未定义符号应只有 `xiaotai_time_us`、`xiaotai_clock_unix_ms` 和 `xiaotai_kv_init_boot`。此步骤验证 32 位目标上的公开声明和对齐约束。完整链接、启动和栈水位需要另行验证。

## 在隔离副本重放 Build 31

继续使用同一 Git Bash 窗口。按 [版本清单](../../third_party/byle-sdk.pin) 获取 SDK 和[历史补丁](https://github.com/tangeai/xiaotai/tree/1b5d8cefb90e9c3064be84edc9a9bdaea62d8fb5/third_party/patches)。保留 SDK 父提交用于错误版本测试。参考分支只取指定文件，无需检出旧应用或预编译库。

```bash
byle_pin() {
  python -c 'import json,sys; print(json.load(open("third_party/byle-sdk.pin", encoding="utf-8"))[sys.argv[1]])' "$1"
}
sdk="$work/sdk"
ref="$work/build31"
git clone -c core.autocrlf=false --no-checkout "$(byle_pin repo)" "$sdk"
git -C "$sdk" checkout --detach "$(byle_pin commit)"
git -C "$sdk" -c tar.umask=0002 archive --format=tar "$(byle_pin commit)" | sha256sum
git init -q "$ref"
git -C "$ref" remote add origin https://github.com/tangeai/xiaotai.git
git -C "$ref" fetch --depth=1 --filter=blob:none origin "$(byle_pin build31)"
git -C "$ref" restore --source=FETCH_HEAD --worktree -- third_party/byle-sdk.pin \
  third_party/patches third_party/tools/{byle_patchset,apply_byle_patches,check_byle_patches}.py
python -B third_party/tools/verify_byle_baseline.py --sdk "$sdk" --reference "$ref"
```

材料齐备后可离线重复最后一条命令。脚本校验 SDK 提交及归档，再在临时克隆里验证错误版本拒绝、预检零写入、首次更新 25 个文件、再次应用内容不变、最终 25 个文件通过原工具核验。输入 SDK 的本地修改不参与重放。

`reference_sha256` 覆盖原清单、三个脚本、`series` 及九个模板。文件按相对 `third_party/` 的路径排序，CRLF 归一为 LF 后各取 SHA-256。每行由小写十六进制摘要、两个空格、路径和 LF 组成，对全部行再取 SHA-256。脚本仅运行核对过的临时副本。

旧模板 `0001` 和 `0006` 仍引用旧平台和工程路径。重放只用于核对迁移前的行为。3.0 的平台实现和最小工程需单独适配这些依赖。请勿提交 SDK、安装包、目标文件或固件。

## 单调时钟与等待

在 Linux 或 WSL 运行 `python3 tools/run_3_0_host_tests.py -R '^port_byle_time$'`。
测试用模拟寄存器和调度器覆盖启动偏置、跨 tick 采样、回绕、零延时、提前唤醒和长等待分段。

继续使用上文 Git Bash 窗口中已核验的干净 SDK。厂商头使用内联汇编，目标文件按 GNU C11 编译。

```bash
inc="$sdk/include_lib"
"$tc/bin/clang.exe" -target pi32v2 -mcpu=r3 -integrated-as -std=gnu11 -Oz -Wall -Wextra -Werror \
  -isystem "$tc/pi32v2-include" -I port/include -DCONFIG_CPU_BR28 -DCONFIG_UCOS_ENABLE \
  -isystem "$inc" -isystem "$inc/system" -isystem "$inc/system/generic" \
  -isystem "$inc/driver" -isystem "$inc/driver/cpu/br28" \
  -isystem "$inc/driver/cpu/br28/asm" -isystem "$inc/system/os" \
  -I port/common -c port/byle/time.c -o "$work/time.o"
"$tc/bin/llvm-objdump.exe" -h "$work/time.o"
"$tc/bin/llvm-nm.exe" -u "$work/time.o"
```

- 固定版本的 `system.a` 将 `jiffies` 初值设为 10，频率为 100 Hz。使用核 0 的计数器在 tick 内插值。升级 SDK 时复核初值、频率和定时器重装行为。
- 最小工程启动时，在 SDK 定时器可用后由单个任务调用私有的 `byle_time_init()`，失败须报告并停止依赖计时的启动步骤。它注册一个允许低功耗的每小时采样回调，保证两次采样间隔小于 32 位 tick 的半周期。
- 后续互斥锁、信号量和队列操作各用一个 `byle_wait_deadline()`。每次等待前调用 `byle_wait_next()`，轮询走非阻塞接口，永久等待单独处理，只有有限等待使用返回的正 tick 数。每段最多 65535 tick，醒来后按同一截止时间重算剩余量。
- 这个步骤只编译目标文件。完整链接、双核与中断下的时间单调性、同优先级让出、低功耗唤醒和 UART 5 ms 边界均待实板验证。

## 本次启动的 Unix 毫秒时钟

固定 SDK 的 `gettimeofday()` 取自 `jiffies_msec()`，没有提供可信的日历起点。
`time.c` 为共享 `clock_gate.c` 提供 `clock_wall_set` 和 `clock_wall_ms`。
每次启动先返回 0，不读取或改写 RTC 和 VM。即便启用 `trust_kept_time`，本端口也没有跨重启的保留时间。

在 `byle_time_init()` 成功且共享时钟初始化后，任务可用 `xiaotai_clock_set_unix_ms()` 写入可信 UTC 毫秒。
时间必须严格晚于 `XIAOTAI_CLOCK_VALID_AFTER_S`。使用前检查 `xiaotai_clock_synced()`。
读写在同一把计时锁内采样，按校准后经过的整毫秒推进，到 `INT64_MAX` 饱和。
校时可以后退，不改变等待截止时间。毫秒是表示单位，实际精度取决于计数器、休眠和校时源。
日历时钟接口供任务使用，中断计时仍用 `xiaotai_time_us()`。

在 `xiaotai_clock_init` 的 `timezone` 字段或 `xiaotai_clock_set_timezone()` 指定 POSIX 规则。
`NULL` 和空串使用 UTC，`CST-8` 表示东八区。夏令时须给出起止规则，例如
`EST5EDT,M3.2.0/2,M11.1.0/2`。支持 `M月.周.星期`、`J1..365`（跳过闰日）
或从零开始的年内日数，切换时间按切换前的本地时间计算，默认 02:00，小时范围为 0 到 24。
不读取系统时区数据库。无法解析的规则返回 `XIAOTAI_FAIL`，保留原配置。
`xiaotai_clock_local()` 要求 UTC 秒和偏移后的本地秒都在 `0..INT32_MAX` 内，
超出此范围返回 `XIAOTAI_ERR_INVALID_ARG`。设置时区不会使时钟变为已同步。

主机运行 `python3 tools/run_3_0_host_tests.py -R '^port_byle_(sync|time)$|^port_clock'`。
`port_byle_sync` 使用共享门禁和模拟调度器验证启动、跨 tick、校时交错、回绕和饱和。
主机还覆盖时区切换、闰日、跨年和 32 位时间边界。
固定运行库提供 `gmtime_r`，SDK 的 `tzset` 不处理规则。仅在编译 `common/clock_gate.c`
时重定向下列三个调用，复用共享时钟锁，不修改进程环境或其他模块的 libc 符号。
在上述 Git Bash 窗口可验证目标文件的可重定位链接。

```bash
for unit in byle/time byle/sync byle/mem byle/timezone common/clock_gate common/clock_ntp; do
  zone_flags=()
  if [[ "$unit" == common/clock_gate ]]; then
    zone_flags=(-Dsetenv=byle_zone_setenv -Dtzset=byle_zone_apply -Dlocaltime_r=byle_zone_localtime_r)
  fi
  "$tc/bin/clang.exe" -target pi32v2 -mcpu=r3 -integrated-as -std=gnu11 -Oz -Wall -Wextra -Werror \
    -mllvm -pi32v2-large-program=true -DCONFIG_CPU_BR28 -DCONFIG_UCOS_ENABLE \
    -I port/include -I port/common -I port/byle/include -isystem "$tc/pi32v2-include" \
    -isystem "$inc" -isystem "$inc/system" -isystem "$inc/system/generic" \
    -isystem "$inc/driver" -isystem "$inc/driver/cpu/br28" \
    -isystem "$inc/driver/cpu/br28/asm" -isystem "$inc/system/os" \
    "${zone_flags[@]}" -c "port/$unit.c" -o "$work/${unit##*/}.o" || exit 1
done
"$tc/bin/pi32v2-ld.exe" -r "$work"/{time,sync,mem,timezone,clock_gate,clock_ntp}.o \
  "$tc/pi32v2-lib/r3-large/libc.a" \
  "$tc/pi32v2-lib/r3-large/libcompiler-rt.a" -o "$work/clock-port.o"
"$tc/bin/llvm-nm.exe" "$work/clock-port.o" | grep -E 'clock_wall_|byle_zone_|gmtime_r'
```

两个 `clock_wall_*`、三个 `byle_zone_*` 和 `gmtime_r` 均应已定义。
网络探测和后台校时尚未接通，不能独立运行完整时钟服务。
双核读写、中断延迟、低功耗唤醒后的误差及重启状态待实板验证。

### 校时服务器的 IPv4 解析

`clock_dns_internal.h` 只供百里端口内部使用。初始状态离线。网络任务在 Wi-Fi 的
`Init_LwIP` 完成、地址和 DNS 就绪后，通过 `byle_clock_dns_link()` 发布非零连接代次。
断网前传 0，重新连接使用新代次。同代通知不打断解析。此入口要求 TCP/IP 线程在投递和回调期间有效。

`byle_clock_dns_begin()` 复制最多四个服务器名，接收单调微秒绝对截止时间，返回非零批次号表示已投递。
一次只接收一个批次。`byle_clock_dns_read()` 仅在就绪时写出网络字节序地址。
到期、取消或换网后不再返回地址。调用方在所有退出路径调用 `byle_clock_dns_finish()`，
若返回假则丢弃该批次的结果。取消只使端口的等待失效，回调不持有调用者栈地址。
解析不会设置时钟或打开同步门禁。网卡事件接线、UDP 探测和后台校时仍需集成。

主机运行 `python3 tools/run_3_0_host_tests.py -R '^port_byle_clock_dns$'`。
以下命令复用上文的 `time.o` 和固定 SDK。应用头沿用 SDK Makefile 的 `LWIP_USE_BT`，
只使用两种配置一致的 IPv4 和回调接口。解析在 TCP/IP 线程执行，不依赖该头的核心锁宏或 DNS 槽数。
链接时应使用 Wi-Fi 专用库。检查四个私有入口、解析函数、投递函数和核心锁均已定义。

```bash
wifi="$sdk/apps/bylesdk/net_app/net/lwip_2_1_3"
lw="$wifi/lwip/include"
"$tc/bin/clang.exe" -target pi32v2 -mcpu=r3 -integrated-as -std=gnu11 -Oz -Wall -Wextra -Werror \
  -mllvm -pi32v2-large-program=true -DCONFIG_CPU_BR28 -DCONFIG_UCOS_ENABLE -DLWIP_USE_BT \
  -I port/include -I port/common -I port/byle/include -isystem "$tc/pi32v2-include" \
  -isystem "$inc" -isystem "$inc/system" -isystem "$inc/system/generic" \
  -isystem "$inc/driver" -isystem "$inc/driver/cpu/br28" -isystem "$inc/driver/cpu/br28/asm" \
  -isystem "$inc/system/os" -isystem "$lw/src/include" -isystem "$lw/port" \
  -isystem "$lw" -isystem "$lw/src" -isystem "$lw/src/include/lwip" -isystem "$lw/port/arch" \
  -flto -c port/byle/clock_dns.c -o "$work/clock_dns.bc.o"
PATH="$tc/bin:$PATH" "$tc/bin/pi32v2-lto-wrapper.exe" -r --plugin-opt=mcpu=r3 \
  --plugin-opt=-pi32v2-large-program=true -o "$work/dns-lwip.o" \
  "$work/clock_dns.bc.o" "$work/time.o" --start-group "$wifi/lwip_2_1_3_byle.a" \
  "$wifi/lwip_port.a" "$tc/pi32v2-lib/r3-large/"{libc,libcompiler-rt}.a --end-group
"$tc/bin/llvm-nm.exe" --defined-only "$work/dns-lwip.o" | \
  grep -E ' (byle_clock_dns_.*|dns_gethostbyname|tcpip_try_callback|lock_tcpip_core)$'
```

## 同步对象

在 Linux 或 WSL 运行 `python3 tools/run_3_0_host_tests.py -R '^port_byle_'`。
沿用「单调时钟与等待」中的编译器、参数和头文件路径，将该节编译命令末行替换为
`-c port/byle/sync.c -o "$work/sync.o"`。用 `"$tc/bin/llvm-nm.exe" -u "$work/sync.o"`
核对依赖。队列通过 `xiaotai_mem_alloc` 和 `xiaotai_mem_free` 取得及归还指定类型的存储。
最小工程链接完成前，目标文件不能单独烧录。

- 固定 SDK 的 `OSRunning` 是待启动核的掩码。同步等待应在两核启动后调用。
  `os_mutex_pend(m, -1)` 的返回值无法区分成功和忙。轮询使用 `OSMutexAccept`，
  仅在已取得所有权时通过同持有者的 `OSMutexPend` 路径补齐一次嵌套计数。
  若补计数失败，持有者在内核临界区确认所有权并校正仍为零的计数，再通过 `OSMutexPost` 撤销获取。
  该行为依赖固定 SDK，升级时须复核上述路径、原优先级保存及一次解锁后能否再次获取。
- 队列按值复制。零超时只等待正在执行的短暂内部操作结束，随后在锁内判断满或空，不等空位或消息。
  有限等待共用一个截止时间。持锁时更新状态并预留唤醒次数，解锁后才通知等待任务。
- 二值信号合并重复通知。
  事件组只用低 24 位，匹配的等待者共享清除前的快照。阻塞等待的临时信号量位于调用者栈上，
  到期与置位同时发生时，已由置位方摘下的等待者须完成唤醒交接后才能返回。
- 最小工程实板待验。用两个不同优先级任务交替抢锁、释放、超时并检查优先级继承。
  在双核及中断下验证信号唤醒、临界区内读时和出区后的中断恢复，确认高优先级不可屏蔽中断
  不会重入同一把自旋锁。记录多等待者并发置位、队列满载和复位时的唤醒与栈水位。

## 内存分配与诊断

本实现面向锁定 SDK 的 `src/board_bylestudio_cfg.h`，其中关闭了 PSRAM。
`BULK` 和 `INTERNAL` 共用片内普通堆，`DMA` 只申请原厂连续物理页。
分配失败返回空指针。对齐后的指针只能交给 `xiaotai_mem_free`，由端口按原始基址和来源释放。
预算还要计入记录、对齐填充和原厂分配粒度。启用 PSRAM 前需另行适配外部堆及地址判断。

- 普通堆的 `free` 和 `minimum_free` 分别取当前余量与自启动以来的低水位。
- `DMA` 的 `free` 取 `xPortGetPhysiceMemorySize()`，即与 Build 31 相同的空闲物理字节数。
  原厂已将页数换算为字节。物理页与普通堆共享，两个读数不能相加，空闲页也不保证连续。
  后续做内存准入时须在分配失败路径处理碎片和竞争。
- 两类区域的总容量、最大连续块及其低水位、物理页历史低水位均无对应查询，相关字段返回 0。
  `samples` 仅记录采样次数。RTC 快速堆、全局分配失败钩子及堆跟踪均报告不支持。

在 Linux 或 WSL 运行 `python3 tools/run_3_0_host_tests.py -R '^port_byle_'`。
在上文 Git Bash 窗口用相同参数编译 `mem.c`，然后检查三个目标之间的引用。

```bash
"$tc/bin/clang.exe" -target pi32v2 -mcpu=r3 -integrated-as -std=gnu11 -Oz -Wall -Wextra -Werror \
  -isystem "$tc/pi32v2-include" -I port/include -DCONFIG_CPU_BR28 -DCONFIG_UCOS_ENABLE \
  -isystem "$inc" -isystem "$inc/system" -isystem "$inc/system/generic" \
  -isystem "$inc/driver" -isystem "$inc/driver/cpu/br28" \
  -isystem "$inc/driver/cpu/br28/asm" -isystem "$inc/system/os" \
  -c port/byle/mem.c -o "$work/mem.o"
"$tc/bin/pi32v2-ld.exe" -r "$work/time.o" "$work/sync.o" "$work/mem.o" -o "$work/byle-os-mem.o"
"$tc/bin/llvm-nm.exe" -u "$work/byle-os-mem.o"
```

未解析项中应无 `xiaotai_*`。可重定位链接仍保留原厂与运行库引用。
最小工程实板待验。对照分配前、持有时、释放后的堆和物理页读数，验证实际外设 DMA 收发、
分配失败恢复、关缓存期间的片内访问与任务栈水位。

## 任务生命周期与栈复用

本节覆盖任务创建、退出、身份、优先级、栈检查与通知。最小工程和实板验收留待后续。
固定版 BR28 的 `OSRunning` 是启动位图，两核都就绪时为 0。普通任务使用原厂优先级 1 至 31，
数值越大优先级越高。指定核可选 0 或 1，未指定时沿用 SDK 默认的核 0。

### 内存归属

- 固定 SDK 的 `os_task_create_affinity_core` 先申请 TCB，`os_task_create_static` 仍调用
  `pvPortVMallocStack`。包装函数没有提供内核创建失败后完整撤销两次分配所需的信息。
- 端口直接调用原厂 `OSTaskCreate`。含 TCB 的记录用 `INTERNAL`，栈按调用方指定的
  `INTERNAL` 或 `BULK` 分配。两者当前都来自片内 SDK 普通堆。按 Build 31 保留至少 1024 字节，
  基址与总长度均按 128 字节对齐，向上取整后转成 32 位字数。栈顶传最后一字的地址。
- 固定版 `system.a` 的 `OS_TASK_DEL_HOOK` 在 `fork_thread == 0` 时会调用
  `vPortVFreeStack` 和 `free`。本端口将该字段设为 1，保留调用方所有权。创建失败由创建方回滚。
  成功后只允许端口回收任务删除工作线程。升级 SDK 必须重新核对 TCB 布局、创建和删除钩子、
  调度器双核退出条件与栈边界。不能把普通堆的栈交给 VM 栈释放函数。

### 退出与复查

- 独立回收任务 `xt_reap` 在首次创建时启动，驻留一个静态 TCB、2048 字节静态栈和一个二值信号。
  不依赖业务循环。工作线程记录自带链表节点，退出时不另申请内存。
- 入口返回和显式退出走同一路径。创建已返回、线程已退出且所有发送方都已返回后，回收方核对唯一名称及 TCB，
  调用原厂 `os_task_del`。内核等待两个 CPU 的当前与待运行引用都解除。删除成功才依次归还栈和记录，
  由 SDK 堆复用。删除失败保留内存并延后重试。禁止其他代码按名字外删端口任务。
- 借用原厂任务时，原生所有者仍负责其生命周期。原厂栈深度查询提供容量，
  无法据此确定历史最少空闲量，`xiaotai_task_current_stack_free()` 暂按契约返回 0。

在 Linux 或 WSL 运行 `python3 tools/run_3_0_host_tests.py -R '^port_byle_'`。
用上文内存编译命令的参数，将末行改成 `-c port/byle/task.c -o "$work/task.o"`，再执行

```bash
"$tc/bin/pi32v2-ld.exe" -r "$work/time.o" "$work/sync.o" "$work/mem.o" "$work/task.o" -o "$work/byle-tasks.o"
"$tc/bin/llvm-nm.exe" -u "$work/byle-tasks.o"
```

未解析项中应无 `xiaotai_*`。最小工程实板待验。两核交替执行短任务，分别验证立即退出、正常返回、
同名并发和低内存失败。记录回收前后的堆、物理页、原厂任务数，以及实际栈保护边界和回收任务水位。

### 任务通知与唤醒

- 固定 BR28 的 `system.a` 提供 uC/OS 信号量和任务队列。复用本端口的二值信号，
  不占用原厂消息队列。仅任务上下文可用。先发后等有效，消费前多次通知只保留一次。
- 等待 0 毫秒只检查并清除已有通知。有限等待沿用同一个单调截止时间，按 100 Hz 向上取整，
  每段最多 65535 tick。只有 `XIAOTAI_WAIT_FOREVER` 向 `OSSemPend` 传 0。
- 发送方在任务表锁内核对 TCB 地址与不重复的序号，登记在途发送后解锁。
  `OSSemPost` 可能立即调度接收方。退出后拒绝新发送，最后一个在途发送结束时重新检查回收条件。
  旧句柄不能唤醒复用同一地址的工作线程。通知对象初始化失败时，创建方归还栈与记录。
- 工作线程记录内含独立信号，固定工具链下共 280 字节，不含栈和堆元数据。
  `max_align_t` 对齐为 4 字节，记录按实际所需的 8 字节显式分配。
- 另预留 4 个常驻 SDK 调用者槽，共 576 字节，不限制端口创建的任务数。原厂任务先调用
  `xiaotai_task_borrow_current` 取得可通知身份，重复借用共享同一槽，满时返回
  `XIAOTAI_ERR_NO_MEM`。未借用时没有可投递身份，有限等待只消耗超时，永久等待无法唤醒。
  临时原厂调用者须走 `xiaotai_task_exit` 注销，等待在途发送结束再交还槽。
  绕过端口直接删原厂任务无退出通知，不能保证槽回收或区分同址重建。

在 ACE86S 底板 V3 上，跨核先通知后等待、超时边界、连续通知、唤醒后立即退出及同址重建仍待实板验证。
任务记录、原生调用者槽和栈的实际内存占用需结合最小工程链接图与实测栈水位核对。

## KV 存储

端口复用 `port/common/kv_worker.c`，只在工作线程中通过 `syscfg_read` 和 `syscfg_write`
访问一个独占的 VM 条目。字符串、二进制及各宽度的有符号和无符号整数分别保存类型。

### 启用条件与数据保护

- 默认未分配条目，初始化返回 `XIAOTAI_ERR_NOT_SUPPORTED`。集成前先核对实际固件的 ID 表，
  确认与厂商功能和旧数据都不冲突，再用 `XIAOTAI_BYLE_KV_VM_ID` 指定已独占预留的用户 ID
  （固定 SDK 范围为 1 至 49）。范围检查不能证明条目空闲。
- 仅在已确认全新的专用条目上，由出厂配置流程预置十字节空镜像
  `58 4b 56 01 00 00 00 00 00 00`。头部为 XKV、版本 1、负载长度和负载 CRC32，数值按小端保存。
  固定 SDK 的 `VM_READ_DATA_ERR` 可能表示条目缺失或校验失败。端口遇到读错、未知格式或损坏数据时
  拒绝初始化，不自动创建、格式化或迁移旧数据。
- 所有命名空间合计最多 4095 字节，含十字节头。每项占五字节元数据、命名空间和键名字节及值，
  字符串值含结尾零。修改在私有镜像内完成，容量不足时整批放弃。删除仅移除当前镜像中的目标键
  或命名空间，无法保证闪存旧副本已物理清除。该格式不提供加密。

### 写入结果与内存

异步调用成功表示请求已受理。`xiaotai_kv_flush` 等待队列和回调排空，不汇总写入结果。
用 `xiaotai_kv_commit_async` 的回调取得本批结果，用 `xiaotai_kv_stats` 查看累计失败次数。
有改动的批次调用一次 `syscfg_write`，要求返回完整长度，并立即读回核对长度与全部字节。
写入超时或校验失败后应重读确认。即时读回不能证明断电后持久化或断电原子性。

打开时申请 4095 字节片内缓冲，写入前再申请同样大小的读回缓冲。
分配失败返回 `XIAOTAI_ERR_NO_MEM`，不发起写入。释放前清零两份临时镜像。
另计共享工作线程的片内栈、队列、作业槽、大值缓冲、分配开销和原厂 VM 内存。

### 验证方法

在 Linux 或 WSL 运行 `python3 tools/run_3_0_host_tests.py -R '^port_byle_kv$'`。
主机用独立进程间保留的模拟 VM 检查重启读回、删除和错误处理。
在上文内存编译参数中补充 `-I port/byle/include -I port/common`，分别编译
`port/byle/kv_vm.c`、`port/byle/log.c`、`port/common/kv_worker.c` 和 `port/common/log_gate.c`。
仅编译探针可用 `-DXIAOTAI_BYLE_KV_VM_ID=1` 覆盖启用路径，不能据此分配实板 ID。
两个共享源文件按下一节选择 BR28 原子操作头。

```bash
"$tc/bin/pi32v2-ld.exe" -r "$work"/{time,sync,mem,task,kv_vm,kv_worker,log_gate,log}.o -o "$work/kv-port.o"
"$tc/bin/llvm-nm.exe" -u "$work/kv-port.o"
```

可重定位链接应无未解析的 `xiaotai_*`。最终固件仍需解析厂商库、C 运行库及 `__sync_*` 原子操作。
ACE86S 底板 V3 的冷启动和断电读回、删除后重启、VM 满载与回收、堆低水位及工作线程栈水位待实板验证。

## BR28 C11 原子操作与目标链接

在 Git Bash 中为使用 `xiaotai/port/atomic.h` 的 C 源文件添加以下参数。
平台头先引入固定宽度整数类型，再使用 pi32 工具链自带的 `stdatomic.h`，保留调用方的 C11 内存序。

```bash
-I port/byle/include '-DXIAOTAI_PORT_ATOMIC_HEADER="xiaotai_atomic_port.h"' -mllvm -pi32v2-large-program=true
```

使用固定 SDK 的 `r3-large` 配置，在目标文件后链接同一工具链的 `libcompiler-rt.a`
（SHA-256 `d91de93147d28e47deb9537c7b7b8d9d01ce7d1640eee955e2ae344d7107a6b0`）。
SDK 已在最终链接时引入该库。独立检查上文的可重定位对象时可运行以下命令。

```bash
"$tc/bin/pi32v2-ld.exe" -r "$work/kv-port.o" "$tc/pi32v2-lib/r3-large/libcompiler-rt.a" -o "$work/resolved.o"
"$tc/bin/llvm-nm.exe" -u "$work/resolved.o"
python -B port/byle/tests/check_atomic_link.py
```

`resolved.o` 仍依赖 SDK 和 C 库，应无未解析的 `__sync_*` 或 `__atomic_*`。
测试读取 `BYLE_PI32_DIR`，检查共享 KV 和日志代码的 LLVM 内存序及可重定位链接。
另用日志读写入口做 LTO 链接，缺库时应报告 1、4 字节的交换与比较交换共四个缺失符号。
补库后检查四个实际调用和定义，链接得到的 ELF 无未定义符号，仅用于检查链接，不能烧录。

当前只验证了任务上下文所用代码的编译与链接。原子对象应位于自然对齐的可写 CPU 共享 RAM。
原子加载也可能生成比较交换，不能用于只读区或外设寄存器。
固定运行库直接保存和恢复中断配置并执行 `lockset`、`flush` 和 `lockclr`，
不经过 SDK 的全局锁嵌套计数。不要在持有该锁时嵌套调用，也不要在不可屏蔽中断中使用。
跨核可见性、中断状态恢复和最坏延迟仍需在硬件上验证。

## 应用日志与系统日志

普通任务在双核调度、单调时基、片内分配和原厂调试控制台可用后调用 `xiaotai_log_start()`。
在启动其他日志使用者前检查 `byle_log_ready()`，未就绪时应报告启动失败或重试。
重复启动不会创建第二个输出任务。此检查只确认输出任务已创建且调用上下文合适，不确认串口送达。

- 应用使用共享 `log_gate.c` 的级别和模块过滤，阈值的异步保存与恢复由 `log_store.c` 和 KV 提供。
  日志宏在调度未就绪、中断、关中断和 SDK 全局 CPU 锁内跳过输出与参数求值。
  只在普通任务的锁外调用，勿在实时回调中格式化，也不要在持锁时直接调用共享原子门禁。
- 发送方把 `级别 (启动后毫秒) 模块: 正文` 写入 4 个 256 字节静态槽之一。行内 CR、LF 和 NUL 替换为空格。
  超过 254 字节时回退到完整 UTF-8 字符并以 `...` 收尾，另留换行和终止符。只记录已脱敏的诊断信息，
  禁止传入密钥、口令、令牌、设备标识和用户内容。输出端不会自动识别敏感字段。
- 低优先级任务使用 2048 字节片内栈，按预留顺序在锁外调用固定 SDK 的 `puts`，该函数不补换行。
  原厂输出可能等待互斥量、增加时间前缀或轮询 UART，串口关闭时也可能无输出。
  槽满不等待，`byle_log_dropped()` 统计端口丢弃的行和格式化失败。复位前不保证排空。
- 系统阈值仅控制 SDK `log_print`。关闭、错误、警告、信息、调试依次映射为 5、4、3、2、1，
  可选上限受编译时 `__LOG_LEVEL` 限制。对原厂直接调用的 `printf`、`putchar` 或裸串口写入无效。

主机运行 `python3 tools/run_3_0_host_tests.py -R '^port_byle_log$'`。
在上述 Git Bash 环境下可用原厂库检查可重定位链接。

```bash
units=(byle/{log,time,mem,task,sync,kv_vm} common/{kv_worker,log_gate,log_store})
objects=()
for unit in "${units[@]}"; do
  obj="$work/${unit##*/}.bc.o"
  "$tc/bin/clang.exe" -target pi32v2 -mcpu=r3 -integrated-as -std=gnu11 -Oz -Wall -Wextra -Werror \
    -mllvm -pi32v2-large-program=true -DCONFIG_CPU_BR28 -DCONFIG_UCOS_ENABLE \
    '-DXIAOTAI_PORT_ATOMIC_HEADER="xiaotai_atomic_port.h"' \
    -I port/include -I port/common -I port/byle/include -isystem "$tc/pi32v2-include" \
    -isystem "$inc" -isystem "$inc/system" -isystem "$inc/system/generic" \
    -isystem "$inc/driver" -isystem "$inc/driver/cpu/br28" -isystem "$inc/driver/cpu/br28/asm" \
    -isystem "$inc/system/os" -flto -c "port/$unit.c" -o "$obj" || exit 1
  objects+=("$obj")
done
PATH="$tc/bin:$PATH" "$tc/bin/pi32v2-lto-wrapper.exe" -r --plugin-opt=mcpu=r3 \
  --plugin-opt=-pi32v2-large-program=true -o "$work/log-sdk.o" "${objects[@]}" \
  --start-group "$sdk/cpu/br28/liba/"{system,cpu}.a \
  "$tc/pi32v2-lib/r3-large/"{libc,libcompiler-rt}.a --end-group
"$tc/bin/llvm-nm.exe" --defined-only "$work/log-sdk.o" | \
  grep -E ' (byle_log_.*|xiaotai_log_.*|log_level|puts|vsnprintf|putbyte)$'
"$tc/bin/llvm-nm.exe" -u "$work/log-sdk.o"
```

应无未解析的 `xiaotai_*`、`byle_*`、`__sync_*` 或 `__atomic_*`。仍需整机配置及 ROM 符号。
调试串口的实际输出、双核并发、队列压力和输出任务的栈水位待实板验证。

## PB1 数字输入

链接 `port/byle/gpio.c` 后，`xiaotai_chip_query` 提供发现表和 GPIO 1.1 的 `XIAOTAI_GPIO_PULL` 能力。
只接受 SDK 的 `IO_PORTB_01`（原生编号 17），`INPUT` 和 `INPUT_PULL_UP` 均启用数字输入、关下拉、开上拉，`initial` 填 0。
仅任务轮询，读出原始 0 或 1。其他引脚、无上下拉、下拉、输出、中断订阅和虚拟绑定均不支持。

装配前须确认引脚复用和原厂按键扫描已让出 PB1。端口拒绝接管输出，独占范围仅覆盖本端口。
同一句柄须串行使用。关闭时恢复原有上下拉和数字输入使能，关闭失败时仅重试关闭。
最小启动工程默认不启用该输入。引脚复用、电平和实际采样间隔待实板验证。上电或复位时请保持按键释放，以免进入下载模式。

对低有效按键，配置 `active_low = true`、`pullup = true`。启动保护从按键任务启动起计 3 秒，
`xiaotai_button_gpio_create` 只配置引脚。保护结束才调用输入部件的 `open` 尝试首次采样。
若读取失败，HAL 在后续轮询中重试。首次有效采样只确定初始状态，若已按下，第一次稳定释放只重新武装。
提前 `open` 再延迟轮询会把保护期内的按下误报为新边沿。
由 HAL 单独消抖。每 10 ms 轮询时，`debounce_ms = 20` 对应连续三个相同采样点，迟到的轮询按经过时间计算。

从仓库根目录运行端口与通用按键单测。

```sh
python3 tools/run_3_0_host_tests.py -R '^(port_byle_gpio|hal_button_gpio)$'
```

## 单麦 PCM 和 DAC 回采

仅在原厂音频子系统已初始化、KWS 等其他使用者已交还 ADC、DAC 输出链独占且内部 RAM 准入通过时，
才可在目标工程中同时编入 `gpio.c` 与 `pcm.c` 并定义 `XIAOTAI_BYLE_PCM=1`。默认不提供 PCM。
端点 0 的采集、参考与播放共用一个设备组，首次打开启动，最后关闭停止。已开始关闭的组只做清理，
待全部关闭后再打开。设备忙时不接管现有通路。功放使能、音量、回声消除处理器及物理就绪探测均不在此接口内。

- 单声道 16 kHz S16LE。采集和参考每块 256 点，各有两个槽。时间戳以 ADC 块完成时刻估算首样本。
  参考任务先定位 DAC 读指针，随后读取 16 kHz 或 48 kHz 的内部回采，后者每三点取一点。
  读取不完整、回调丢失或错过 4 ms 余量时丢弃该对并重新定位。没有有效参考时，配对模式不交付音频。
- 播放单次最多 320 点（20 ms）。只允许一个在途作业。原厂写入可能阻塞，取消不能撤销已经播放的内容。
  等待或取消超时后保留作业及借用，关闭未成功时应重试。停止确认后，任务栈仍由平台异步回收。
- 两个任务各申请 4096 字节内部栈，另需静态缓冲、任务控制块和原厂音频堆。原厂通道转换及重采样
  可能动态分配内存，不能依靠打开失败来代替内存准入。
- ADC 回调用独立临界区认领缓冲并发布完整块。在临界区外复制数据和唤醒任务。停止时先撤销代次，
  再移除回调，等在途唤醒结束后才回收信号。双路同时开启时，任一环满都丢弃整对新块。
- 有限等待按调度节拍轮询。每次醒来先检查数据或终态，仍未完成再判断超时。100 Hz 时请求
  1 ms 也可能跨过 10 ms 节拍。

在仓库根目录用 Git Bash 和 Windows Python 3.12 复核目标对象。设置 `BYLE_PI32_DIR` 为上述
工具链的 pi32 目录，`BYLE_SDK_DIR` 指向本地 SDK Git 仓库。以下命令只读取固定提交并临时编译
启用 PCM 的 `gpio.c` 和 `pcm.c`，对照 `capture` 的反汇编和重定位检查直接调用。调用者持有
原厂中断锁，不能在这里嵌套运行库的全局原子锁。此检查范围不含最终固件的间接调用。

```sh
(
  set -eu
  : "${BYLE_PI32_DIR:?}" "${BYLE_SDK_DIR:?}"
  tmp="$(mktemp -d)"
  trap 'rm -f "$tmp/sdk.tar" && rmdir "$tmp"' EXIT
  pin="$(python -c 'import json; print(json.load(open("third_party/byle-sdk.pin"))["commit"])')"
  git -C "$BYLE_SDK_DIR" -c core.autocrlf=false -c tar.umask=0002 archive --format=tar "$pin" > "$tmp/sdk.tar"
  python -B port/byle/tests/check_pcm_irq.py "$tmp/sdk.tar"
)
```

运行 `python3 tools/run_3_0_host_tests.py -R '^(port_byle_pcm|port_byle_gpio|hal_byle_pcm)$'`
验证模拟原厂接口下的借还、重试与时序。实际采播、时钟偏差、回采对齐、栈和堆水位待实板验证。

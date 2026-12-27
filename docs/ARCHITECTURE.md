# 技术架构与关键排错记录 / Technical Architecture

本文档记录 **OPPO Pad 4 Pro（OPD2409 / SM8750P）** 在零闪存 Kexec 架构下运行原生 Linux 7.4 + Ubuntu 26.04.1 LTS + GNOME 50 Wayland 时遇到的核心平台问题与工程解法。

---

## 1. 零闪存 GKI 6.6 Kexec 架构（`kexec/`）

OPPO Pad 4 Pro（国行 C.35）的早期 Fastboot 通信受限且原厂 `fastbootd` 不支持 `fastboot boot`，为了在不触碰 `boot_a` / `init_boot_a` / `vendor_boot_a` / `super` 的前提下安全启动原生 Linux，我们构建了一套运行在 ColorOS Android 16 GKI 6.6.118 内核上的热启动链路：

1. **内核模块 `opd_kexec_gki66.ko`**：
   - 通过 `register_reboot_notifier()` 挂接在 `LINUX_REBOOT_CMD_RESTART2("shell")` 路径上；
   - 触发前关闭所有从核（`PSCI CPU_OFF`），屏蔽中断与缓存，执行 AArch64 MMU-off 物理跳转跳板 `opd_kexec_tramp.S`，将控制权以标准 ARM64 Linux boot protocol（`x0 = dtb_pa`）交给目标 `Image`。
2. **解除 OPLUS PMIC S2 硬件看门狗（`boot-ubuntu.sh`）**：
   - ColorOS 的 `oplus_bsp_dfr_pmic_watchdog` 会在硬件层保持一个 ~128–254 秒的 PMIC 复位计时器；若 Kexec 前未显式解除，进入 Ubuntu 两分钟后会被 PMIC 强行硬复位。
   - 解决：在加载前向 `/proc/pmicwd_config` 写入 `0 254 7` 并校验 `enable = 0`。
3. **GICR LPI 表自动保留（Wi-Fi 7 / PCIe MSI 必备）**：
   - 跨 Kexec 后 GICv3 ITS/Redistributor 的 `PROPBASER` / `PENDBASER` 物理地址仍被硬件持续使用；若新内核将这些页分配为普通 RAM，会导致随机内存破坏或 Wi-Fi 7 崩溃。
   - 解决：`OPD_KEXEC_IOC_GET_GICR_LPI` 读取全部 8 核 GICR 的 LPI 物理范围，用户态 `opd_kexec_load` 自动将这 9 段 64 KiB 区域注入目标 DTB 的 `/memreserve/`。

---

## 2. 动态 Stage-2 安全内存回收器（`opd_kexec_gki66_main.c` + `opd_kexec_load.c`）

### 问题现象
SM8750 运行在 Qualcomm Gunyah EL2 Hypervisor 之下，ColorOS 运行期间会通过 `hyp_assign` / `qcom_dma_heaps` 将部分物理内存划归 TrustZone / 保护 VM（在 HLOS EL1 的 Stage-2 页表中被取消映射）。如果 Linux 直接使用静态 `/proc/iomem` 里的全量 RAM，访问到这些「Stage-2 空洞」时会瞬间触发不可恢复的 **Synchronous External Abort**。

### 解决方案（v1.3 紧凑 512 段 + 有界 2 MiB `Pass B3` 扩容架构）
- **ColorOS 侧零闪存轻量清理（`boot-ubuntu.sh`）**：Kexec 前先执行 `am kill-all` 释放闲置 Android 后台缓存进程，再触发 `drop_caches=3` 与 `compact_memory=1` 整理高阶页块（全程零闪存写）；
- **安全预算与白名单边界（`opd_kexec_load.c`）**：维持 **`MemAvailable - 640 MiB`** 安全余量与原厂干净 12 个 `allowed_banks`（绝不触碰 `/reserved-memory`、GICR LPI 或 `0x8c0000000–0x900000000` 历史 Stage-2 故障带），并在改写 DTB 前一次性提取并锁定原始允许区，修复旧版二次解析截断问题；
- **版本化 V3 紧凑 UAPI（512 段仅 2,344 字节）**：核验 Linux 7.4 D1（`CONFIG_EFI` + `CONFIG_ARM_GIC_V3_ITS`）的 `memblock.memory.max = 1,024`、`memblock.reserved.max = 137`（512 段下扩容前 `reserved` 保守上界 `≤29 / 137`）。保留 V1（112 段）/ V2（192 段）向后兼容，新增 V3（`OPD_KEXEC_IOC_HARVEST_RAM_V3`）采用 2 MiB 紧凑编码 `{u16 start_2m; u16 len_2m;}` 将 512 段控制在单个 4 KiB 页内，彻底消除碎片态下 Pass C 的数百 MiB 截断丢弃；
- **五阶段回收 + 2 MiB pageblock 适配（`opd_kexec_gki66_main.c`，仅新增经 C.35 `system_dlkm.img` CRC 核验的 `ktime_get`）**：
  1. **Pass A + 低址 2M 补洞**：在 `< 4 GiB` 安全区通过 `alloc_contig_range` 保留连续低址块（供 `Image`、DTB、DMA32/CMA/SWIOTLB 与 PSCI bounce），并在 A 末 / B2 后共享 16 次额度填补低址精确 2 MiB 孔；
  2. **Pass B1**：`alloc_pages(GFP_NOWAIT, order=10)` 毫秒级瞬收所有已空闲 4 MiB 连续块（带脱敏地址带拒绝统计 `rej_band`）；
  3. **Pass B0（`Bridge1-cutoff` + 线性扫描）**：先优先桥接合并后严格高于门槛的 4 MiB 高址空隙，再线性扫描 `>= 4 GiB` 允许区，遇 `-ENOMEM` 立即停止；
  4. **Pass B2 + 有界 2 MiB `Pass B3`（v1.3 新增）**：契合 GKI 6.6 真实 `pageblock_order = 9`（2 MiB）粒度，在 B2 后按「2M 空洞 → 4M 空洞两半 → 长段外缘 → 剩余槽」有界执行 `alloc_contig_range(..., 512)`（512 次上限、500 ms 软时间预算、8 KiB 位图防重扫、区间查重、遇 `-ENOMEM` 立即停止）；
  5. **Pass C + Pass D**：合并保留最多 512 段后，在关中断前对**每一个保留页（含 4M/2M 全部 4 KiB 页）执行真实 EL1 硬件物理读取校验**（`proof=0x0`），并通过 `/dev/opd_kexec_i9` 只读 `.read` 接口将 `OPD-V13-K1` 同轮无损回读至 stdout；
- **SPMI C1 三次有界校验加固**：对 `opd_write_and_verify_c1()` 实施最多 3 次有界校验（首次 6 字节回读不符先立即重读区分总线毛刺，持续不符仍安全中止），消除偶发单字节 SPMI 竞态；
- **PSCI Bounce 补丁（`15-psci-low4g-bounce.patch`）**：保证热启动 SMP 拉起从核时，传递给 TrustZone/PSCI 的引导栈与参数始终位于低 4 GiB 物理安全区。
- **实测结果**：
  - 常规重启态（202 段）：在 `MemAvailable = 10,723 MiB` 下实现 **100.0% 预算利用率（`10,080 / 10,080 MiB`、`0 MiB` 丢弃）**，`Pass B3` 耗时 `222.4 ms` 额外回收 `+188 MiB`（命中率 `26.8%`），Ubuntu 可用物理内存达 **`9.55 GiB`（`MemTotal: 10,013,924 kB` / `9.6Gi`）+ `4.80 GiB` zram（总有效内存 `14.4 GiB`）**；
  - 碎片态日常脚本实测（353 段）：`9,636 MiB` 收割、**`0 MiB` 丢弃**，Ubuntu `MemTotal: 9,553,996 kB`（`9.11 GiB` + `4.6 GiB` zram），同时完整恢复 `32 MiB CMA`（`PSI = 0 µs`），全程 **0 次 Stage-2 异常 / 0 次 SError**。

---

## 3. Adreno 830 GPU 帧同步卡顿修复（1.08 FPS → 120 Hz 丝滑）

### 根因定位
初期桌面出现触摸、USB 键鼠、亮度滑块全部同步慢一拍，甚至 Chrome 弹出「无响应」。实测 Wayland + Adreno 830 原生渲染仅 **1.085 FPS**（每帧卡顿 ~920 ms），追踪发现是 `msm` 驱动在零闪存 Kexec 后的 `a8xx` GPU 硬件完成中断未能及时唤醒 `drm_sched` fence，每次都要等到 `DRM_MSM` 的超时/兜底回收窗口。

### 解决方案
- 补丁 [`19-msm-retire-poll.patch`](../kernel/patches/19-msm-retire-poll.patch) 引入 `msm.retire_poll_ms` 高精度 `hrtimer` 轮询参数；
- 持久化配置 [`desktop/modprobe.d/opd-msm.conf`](../desktop/modprobe.d/opd-msm.conf)：
  ```ini
  options msm enable_preemption=0 retire_poll_ms=1
  ```
- 同时配合 [`05-adreno-a8xx-kexec-rscc.patch`](../kernel/patches/05-adreno-a8xx-kexec-rscc.patch) 在跨 Kexec 时正确重置 GMU/RSCC 状态。
- **实测结果**：`glFinish` 中位延迟从 **~1000 ms** 降至 **1.178 ms**，120Hz Wayland 桌面、浏览器、触控和拓展坞外设延迟彻底消失。

---

## 4. ADSP、6× AW88261 扬声器、双麦克风与干净重启

1. **ADSP 跨 Kexec 预关机（[`16-adsp-kexec-pas-shutdown.patch`](../kernel/patches/16-adsp-kexec-pas-shutdown.patch)）**：
   - ColorOS 启动时已加载并运行 ADSP；Linux 直接重新 `PAS auth_and_reset` 会冲突。加载前先对 `pas_id=1`（ADSP）与 `dtb_pas_id=36` 执行预关机，确保 ADSP + `pmic-glink`（电池 / Type-C PD / DisplayPort Alt Mode）与音频 DSP 干净冷启。
2. **ASoC `runtime->count` 越界修复（[`17-asoc-runtime-count.patch`](../kernel/patches/17-asoc-runtime-count.patch)）**：
   - 修复 SM8750 6 颗 AW88261 功放绑定时的 ASoC 内核 Oops；该修复同时也解决了此前 Ubuntu 执行 `reboot` 时卡在 `wait_for_device_probe` 的问题，现在点击重启可干净返回 ColorOS。
3. **安全增益与麦克风 UCM2（[`desktop/audio/`](../desktop/audio/)）**：
   - 6 颗 AW88261 功放在硬件寄存器侧默认设置 **`-15 dB`** 安全衰减（防止平板扬声器破音或过载损坏），WirePlumber 默认音量 25%；
   - 同时完整配置 WCD939x 双内置立体声麦克风（`48 kHz 2ch` 实测双声道拾音正常）与 DisplayPort/HDMI 音频输出。

---

## 5. 前后双摄打通与 ColorOS `gpi_dma2` GPII 1 冲突修复

### 硬件拓扑（与 OPD2409 原厂 C.35 `live.dtb` 100% 核对一致）
- **后置 13MP 主摄**：SmartSens `SC1300CS`（芯片 ID `0xc658`），挂载于 `cci0@ac7b000`（`0x36`）+ `csiphy4` + `MCLK1`，配 `CN3927` 自动对焦马达（`0x0c`）。
- **前置 8MP 摄像头**：SmartSens `SC820CS`（芯片 ID `0xd154`），挂载于 `i2c9@884000`（`0x10`）+ `csiphy5` + `MCLK4`。

### 关键排错：`gpi 800000.dma-controller: cmd: EV ALLOCATE completion timeout`
- 初次启用双摄后，后置 `sc1300cs`、`cn3927`、`csiphy4/5` 与 `qcom-camss` 全部成功绑定，但前置 `884000.i2c`（硬件 `FIFO_IF_DISABLE=1`，强制走 GPI DMA）在 `gpi_dma2@800000` 上报 `EV ALLOCATE` 超时；而 `v4l2-async` 会等待所有端点就绪才放行 `/dev/media0`，连带拦住了后置主摄。
- **实机对比 ColorOS `/proc/interrupts` 锁定根因**：ColorOS 在启动时为 `884000.i2c` 分配了 **`gpi_dma800000_gpii1`**（`GIC_SPI 589`）且跨 Kexec 保持已分配状态；Linux 默认掩码 `0x1e`（GPII 1..4）会撞上已分配的 GPII 1。而同一控制器的 **GPII 2..4（`0x1c`）** 在 ColorOS 下完全空闲。
- **1 行设备树根治（[`kernel/dts/opd2409-d1-dock.dts`](../kernel/dts/opd2409-d1-dock.dts)）**：
  ```dts
  &gpi_dma2 {
      dma-channel-mask = <0x1c>;
  };
  ```
- **实测结果**：`i2c9` 经由干净的 GPII 2（`GICv3 622`）零报错绑定，`sc820cs` 与 `sc1300cs` 同时就绪；配合 `CONFIG_UDMABUF=y`、[`desktop/camera/ipa-simple/`](../desktop/camera/ipa-simple/) 调优与 `libcamera 0.7`，双摄均由 **Adreno 830 OpenGL ES 3.2 GPU SoftISP** 实时去马赛克输出 **30.00 FPS**（前置 `3256×2448` / 后置 `4152×3120`），GNOME **相机（Snapshot）** 可直接预览与拍照。

---

## 6. 平板虚拟键盘（OSK）全应用适配（`desktop/osk/`）

- 搭配全宽平板虚拟键盘扩展 `osk-tablet@tablet-linux` 与自研 GNOME 50 顶栏一键开关扩展 `osk-toggle@opd2409`；
- 通过 [`desktop/osk/configure-tablet-osk.sh`](../desktop/osk/configure-tablet-osk.sh) 为 Chrome 注入 `--ozone-platform=wayland --enable-wayland-ime --wayland-text-input-version=3`（写入用户目录 `~/.local/share/applications/`，APT 更新不覆盖）并设置全局 `ELECTRON_OZONE_PLATFORM_HINT=wayland` / `QT_QPA_PLATFORM=wayland` / `MOZ_ENABLE_WAYLAND=1`，解决浏览器与跨平台应用无法自动拉起屏幕键盘的问题。

---

## 7. ADSP 传感器套件、4 向自动旋转与磁吸合盖休眠（`desktop/sensors/`）

### 传感器硬件与 ADSP SSC 链路
OPD2409 的加速度计/陀螺仪（Bosch `BMI3x0`）、环境光（`STK37600`）与磁力计（`MXG4300`）挂载于 ADSP 侧的 Qualcomm Sensor Core（SSC），需通过 `fastrpc.ko` + `erhai-sensors`（`hexagonrpcd` + `libssc` + 支持 SSC 的 `iio-sensor-proxy`）以及本机 `persist` 分区的传感器注册表 + OPD2409 `socinfo`（`hw_platform=MTP`、`soc_id=639`）在 ADSP 首次 Attach 时完成初始化。

### 关键排错与工程方案
1. **开机 FastRPC 时序防竞态（`10-opd2409-boot-retry.conf`）**：内核启动约 3.6s 创建 `/dev/fastrpc-adsp-secure` 节点，此时 ADSP GLINK/PDR 通道尚需数十毫秒完成注册，直接 attach 会以 `exit 4` 失败。通过 `ExecStartPre=/bin/sleep 2` 与仅针对 `RestartForceExitStatus=4` 的有限重试，确保冷启动 100% 稳定挂载，同时避免已挂载后循环重启。
2. **休眠/唤醒恢复与 4 向自动旋转守护（`opd2409-autorotate`）**：
   - `erhai-sensors-sleep.service` 在磁吸合盖休眠（`gpio-keys` `SW_LID`）时会自动暂停并在唤醒后重启 `iio-sensor-proxy`，以防 ADSP 持续中断打断深睡；
   - `iio-sensor-proxy` 重启瞬间会先抢占 D-Bus 名称、约 160ms 后才异步完成 SSC 传感器探测，导致 GNOME 50（Mutter）错过 `HasAccelerometer` 并隐藏内置旋转开关；
   - 自研用户态守护进程 [`desktop/sensors/opd2409-autorotate`](../desktop/sensors/opd2409-autorotate) 直接监听 `net.hadess.SensorProxy` 与 `orientation-lock` GSettings，在休眠唤醒后 200ms 内自动重新 `ClaimAccelerometer`，并通过 Mutter 原生 `org.gnome.Mutter.DisplayConfig.ApplyMonitorsConfig`（临时模式 `method=1`，无确认弹窗）精准旋转 `DSI-1`（四向实测校准矩阵 `ACCEL_MOUNT_MATRIX="0, 1, 0; -1, 0, 0; 0, 0, 1"`），外接 HDMI 双屏时自动跳过保护多屏布局。
3. **双入口一键开关（`autorotate-toggle@opd2409`）**：提供顶栏一键图标（位于虚拟键盘图标旁，支持触控轻点）与右上角控制中心原生「自动旋转」快捷磁贴，与系统 `orientation-lock` 实时双向联动；锁定时自动释放加速度计流以省电。

---

## 8. 双路 `SC8547A` 2:1 电荷泵与 PD/PPS · UFCS · SuperVOOC 快充（`v1.2`）

### 硬件拓扑（与 OPD2409 原厂 C.35 `live.dtb` 100% 核对一致）
- **主电荷泵（`pps_cp_primary`）**：SouthChip `SC8547A` 挂载于 `i2c@9a0000`（`i2c_hub_8`）地址 `0x6f`，中断脚 `tlmm gpio163`，挂载 `pmk8550_vadc` 通道 `0x74c`（电池接口 NTC）与 `0x747`（USB 接口 NTC）；
- **从电荷泵（`pps_cp_secondary`）**：SouthChip `SC8547A` 挂载于 `i2c@988000`（`i2c_hub_2`）地址 `0x6f`，高功率阶段与主泵并联（`slave CP: parallel hw profile applied`）。

### 驱动栈与模块化补丁
- 在 [`kernel/d1-opd2409.config`](../kernel/d1-opd2409.config) 开启 3 个纯 `=m` 模块（不改动核心内核 ABI）：
  - `CONFIG_CHARGER_SC8547A=m`（`sc8547a.ko`：双 2:1 电荷泵 + 硬件 OVP/OCP/NTC 保护 + SuperVOOC PHY）
  - `CONFIG_CHARGER_ERHAI_PPS=m`（`erhai_pps.ko`：ADSP USB-PD / PPS 快充状态机）
  - `CONFIG_OPLUS_UFCS_CLASS=m`（`ufcs_class.ko`：UFCS 融合快充协议栈，无需额外闭源固件即可支持高电流档位）
- **Linux 7.4 模块命名空间补丁（[`20-sc8547a-iio-ns.patch`](../kernel/patches/20-sc8547a-iio-ns.patch)）**：上游默认内置编译时未声明 `IIO_CONSUMER` 命名空间，模块化编译时 `modpost` 会拦截 `devm_iio_channel_get` / `iio_read_channel_processed`，补 1 行 `MODULE_IMPORT_NS("IIO_CONSUMER");` 即可完美通过。
- **实机验证结果（酷态科 PD 充电器）**：
  - 主/从 `SC8547A` 双泵均无报错探测，实时监测接口温度（`battery=21.7°C`, `usb=22.3°C`, `errors=0/0`）；
  - `qcom_battmgr` + `erhai_pps` 自动握手 `[PD_PPS]`（`9.14V / 5A` APDO），双电荷泵成功切入 2:1 并联直充（`master engaged 2:1`, `slave CP: parallel hw profile applied`, `cp on buck off`, `VBUS 8.76–8.91V`），高电量段沿电芯温控安全曲线平滑降流；系统休眠或重启回 ColorOS 前自动释放电荷泵并退回 5V。

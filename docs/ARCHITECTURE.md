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

### 解决方案
- **EL1 实测回收（Zero-Assumption Harvesting）**：Kexec 前，内核模块按 `4 MiB` 与 `2 MiB` 粒度向 ColorOS 伙伴系统申请真正属于 HLOS 且当前空闲的连续物理块（预留 `1024 MiB` 余量防 OOM），并在关闭中断前对每一块执行真实 EL1 物理读取校验（`proof=0x0` 确认 100% 位于 HLOS Stage-2 映射内）；
- **4 GiB 以下配额保护**：保留最多 `20` 段 `< 4 GiB` 低地址连续块给 DMA32 / `Image` / DTB / PSCI bounce，其余最多合计 `112` 段动态重写进 DTB `/memory/reg`；
- **PSCI Bounce 补丁（`15-psci-low4g-bounce.patch`）**：保证热启动 SMP 拉起从核时，传递给 TrustZone/PSCI 的引导栈与参数始终位于低 4 GiB 物理安全区。
- **实测结果**：单次热启动稳定回收约 **6.88–6.93 GiB** 连续物理页（Ubuntu 可用 **6.65 GiB RAM + 3.32 GiB zram**），实机连续运行 **0 次 Stage-2 异常**。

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

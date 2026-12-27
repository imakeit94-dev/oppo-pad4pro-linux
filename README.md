# OPPO Pad 4 Pro (OPD2409) 原生 Linux 双系统移植

> 🌐 **Language**: 简体中文 | [English](README.en.md)

将 **原生 ARM64 Ubuntu 26.04.1 LTS + GNOME 50 Wayland** 运行在国行 **OPPO Pad 4 Pro（OPD2409 / OP615CL1 / SM8750P 骁龙 8 至尊版）** 上——采用 **零闪存写入 GKI 6.6 Kexec 热启动架构**，完全不刷写、不修改 Android 启动链（`boot_a` / `init_boot_a` / `vendor_boot_a` / `recovery_a` / `super` 全程零改写），ColorOS 与原生 Ubuntu 一键自由切换、重启即回 ColorOS。

https://github.com/user-attachments/assets/00cc976b-f391-44bf-8361-2baf1e8bddab

> 🎬 **完整演示视频**：[Bilibili (中文)](https://www.bilibili.com/video/BV1FpSMzPEnW/) · [YouTube (1080p)](https://youtu.be/JlVJa1KIzBs)

> ⚠️ **风险与免责声明**：本项目面向具备 Bootloader 解锁、Root（KernelSU）与 Linux 系统操作经验的开发者与极客。尽管采用零闪存 Kexec 架构保护 Android 启动链，但任何分区调整或内核实验均存在数据丢失风险，请在操作前务必完整备份个人数据。本仓库**不包含任何 OPPO / OnePlus / Qualcomm 专有闭源固件或个人设备数据**，用户需从自己的设备合法提取所需固件。

---

## 核心特性与硬件适配状态

所有标注 **✅ 已实机验证** 的项目均已在真实 **OPPO Pad 4 Pro（OPD2409，ColorOS C.35 / Android 16 / GKI 6.6.118，Linux 7.4.0-rc2）** 上跑通实测：

| 子系统 | 硬件规格 | 状态 | 说明 |
| :--- | :--- | :---: | :--- |
| **启动方式** | ColorOS 侧 GKI 6.6 Kexec LKM | ✅ 已实机验证 | 零闪存改写 Android 启动链，Ubuntu 点「重启」干净回 ColorOS |
| **一键切换** | ColorOS 原生 App「切换 Ubuntu」+ 快捷磁贴 | ✅ 已实机验证 | 零权限轻量化 APK（17 KiB），支持无限时日常模式与 10 分钟安全体验模式 |
| **CPU / 内存** | SM8750P 8 核 + 16 GB LPDDR5X | ✅ 已实机验证 | 8 核 SMP 全开；**v1.3 紧凑 512 段 + 有界 2 MiB `Pass B3` 内存回收器**实测 **100% 预算利用率（`10,080 MiB` 收割、`0 MiB` 丢弃）**，Ubuntu 可用物理 RAM 达 **9.55 GiB（`10,013,924 kB` / `9.6Gi`）+ 4.80 GiB zram**（共 14.4 GiB 有效内存）；高碎片态（353 段）亦零丢弃稳拿 `9.11 GiB` + 恢复 `32 MiB CMA` |
| **存储** | UFS 4.0（512 GB） | ✅ 已实机验证 | 独立 `PARTLABEL=linux_rootfs`（ext4）分区，udev 自动隐藏 Android 分区防误操作 |
| **显示** | 13.2" 3392×2400 @ 120Hz CSOT XN242 DSI + 双 KTZ8868 背光 | ✅ 已实机验证 | 120Hz 流畅显示，支持亮度平滑调节与开机默认背光初始化 |
| **GPU** | Adreno 830 v2（Mesa 26.2.6 + MSM DRM） | ✅ 已实机验证 | OpenGL ES 3.2 / Vulkan 硬件加速；`retire_poll_ms=1` 消除帧同步卡顿（`glFinish` p50 `~1.18 ms`） |
| **触控与手写笔** | Novatek NT36536 SPI + 压感手写笔 | ✅ 已实机验证 | 120Hz 触控与手写笔均可用 |
| **键盘与平板虚拟键盘** | Pogo 磁吸键盘 + GNOME 50 全宽平板 OSK | ✅ 已实机验证 | Pogo/蓝牙键盘 + Esc 映射 + 全宽虚拟键盘 + 顶栏一键开关 + Chrome Wayland `text-input-v3` 自动弹出 |
| **Type-C 拓展坞** | USB 3.x OTG / Host + PD + DisplayPort/HDMI 输出 | ✅ 已实机验证 | 单口拓展坞接键鼠、U 盘、外接 HDMI 显示器与 HDMI 音频均正常 |
| **扬声器与麦克风** | 6× AW88261 功放 + WCD939x 双内置麦克风 + ADSP | ✅ 已实机验证 | ALSA UCM2 独立配置（硬件 `-15 dB` 防爆音保护）+ PipeWire 外放/HDMI/双麦录音全通 |
| **前后双摄** | 后置 13MP `SC1300CS`（+ `CN3927` 马达）+ 前置 8MP `SC820CS` | ✅ 已实机验证 | 解决 ColorOS `gpi_dma2` GPII 1 占用冲突；libcamera 0.7 + Adreno 830 GPU SoftISP **双摄 30 FPS**，GNOME 相机直出 |
| **无线网络与蓝牙** | Qualcomm WCN7860 Wi-Fi 7 & Bluetooth | ✅ 已实机验证 | 自动注入 GICR LPI `/memreserve/`；持久化 MAC/BDADDR，Wi-Fi 7 与蓝牙稳定工作 |
| **电池与快充** | 双 `SC8547A` 2:1 电荷泵 + ADSP `pmic-glink` + `qcom_battmgr` + PMK8550 RTC | ✅ 已实机验证 | 实测酷态科 **USB-PD / PPS（`9.14V/5A` APDO）双电荷泵 2:1 并联直充** + USB/电池接口 NTC 温控保护；同步启用 **UFCS** 与原厂 **SuperVOOC** 协议栈，休眠/重启自动退回 5V |
| **传感器与 4 向自动旋转** | ADSP SSC（`bmi3x0` 加速度/陀螺仪 + `stk37600` 环境光 + `mxg4300` 磁力计） | ✅ 已实机验证 | **4 向自动旋转**（实测精准 `ACCEL_MOUNT_MATRIX` + 顶栏一键图标 & 控制中心磁贴 + 休眠唤醒 200ms 自动恢复）+ 自动亮度 |
| **磁吸合盖休眠** | `gpio-keys` Hall 霍尔传感器（`SW_LID`） | ✅ 已实机验证 | 磁吸保护套合盖自动休眠（同步暂停 ADSP 传感器流防耗电）、开盖自动唤醒 |

---

## 仓库目录结构

```text
oppo-pad4pro-linux/
├── README.md                  # 项目总览（简体中文）
├── README.en.md               # Project Overview (English)
├── docs/
│   ├── ARCHITECTURE.md        # 深度技术架构与关键排错记录（Kexec / Stage-2 / GPU / 音频 / 双摄）
│   └── INSTALL.md             # 完整构建、固件提取、部署与日常使用指南
├── kexec/                     # ColorOS 侧零闪存 GKI 6.6 Kexec 模块、动态内存回收加载器与启动脚本
│   ├── opd_kexec_gki66_main.c # GKI 6.6 内核模块（EL1 物理页探针 + GICR LPI 读取 + 核下线）
│   ├── opd_kexec_tramp.S      # AArch64 MMU-off 物理跳转跳板
│   ├── opd_kexec_load.c       # 用户态加载器（动态 Stage-2 安全内存回收 + FDT 实时修补）
│   ├── boot-ubuntu.sh         # 启动入口脚本（自动解除 OPLUS PMIC S2 硬件看门狗）
│   └── build-kexec.sh         # 独立编译脚本
├── kernel/                    # Linux 7.4 (sm8750) 内核配置、设备树、initramfs 与 20 个补丁
│   ├── d1-opd2409.config      # 生产内核配置叠加片段
│   ├── dts/                   # opd2409-d1-dock.dts（日常全功能）、usbhost、rescue 备份设备树
│   ├── initramfs/init         # 极简 BusyBox switch_root（支持 PARTLABEL、opd.session、USB 救援壳）
│   ├── patches/               # 按序编号的 20 个硬件与 Kexec 适配补丁 + series 清单
│   ├── sdam2-trace/           # 可选 PMIC SDAM2 早期启动诊断追踪 + GPU 帧率检测工具
│   └── build-kernel.sh        # 独立跨平台/原生 ARM64 内核编译脚本
├── desktop/                   # Ubuntu 26.04.1 LTS + GNOME 50 桌面与外设配置包
│   ├── install-desktop-pack.sh# Ubuntu 端一键安装脚本
│   ├── apt/                   # APT 优先级锁（保护 SM8750 Mesa 26.2.6 / GNOME 50，屏蔽通用内核）
│   ├── modprobe.d/            # Adreno 830 低延迟参数（retire_poll_ms=1）与模块加载顺序
│   ├── audio/                 # 6× AW88261 + WCD939x 双麦 + HDMI 的 UCM2 / PipeWire / WirePlumber 配置
│   ├── camera/                # libcamera SoftISP 调优（sc1300cs / sc820cs）与一键部署脚本
│   ├── osk/                   # 全宽平板虚拟键盘 + GNOME 50 顶栏开关扩展 + Chrome Wayland IME 配置
│   ├── sensors/               # ADSP 传感器套件配置 + 4 向自动旋转守护服务 + 顶栏/控制中心一键开关扩展
│   ├── udev/ & libinput/      # 相机 buffer 权限、隐藏 Android UFS 分区、Pogo 键盘/Esc 映射
│   ├── network/               # WCN7860 Wi-Fi/BT 地址持久化 + USB-C NCM/ACM 救援脚本
│   └── systemd/               # 背光初始化、蓝牙地址、zram zstd、电源键行为服务配置
└── coloros-app/               # ColorOS 原生一键切换 App（「切换 Ubuntu」+ 状态栏磁贴 + KSU 模块）
    ├── src/ & res/            # 零依赖纯 Android SDK Java 源码与矢量图标
    ├── build-apk.sh           # 一键编译并 v2/v3 签名 APK
    └── ksu-module/            # 备用 KernelSU Action 模块
```

---

## 快速导航

- **想了解这套零闪存双系统如何绕过 Gunyah Stage-2、修好 Adreno 830 卡顿、打通 6 扬声器与前后双摄？**  
  👉 阅读 [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md)
- **想在自己的 OPPO Pad 4 Pro（OPD2409）上从零编译、提取原厂固件并部署双系统？**  
  👉 阅读 [docs/INSTALL.md](docs/INSTALL.md)

---

## 致谢与上游参考

本项目站在开源主线社区的肩膀上构建，特别感谢以下项目与维护者：

- [yzddmr6/linux-sm8750](https://github.com/yzddmr6/linux-sm8750) — SM8750 主线 Linux 7.4 内核与 `sm8750-erhai.dts` 基线（本项目基于 commit `e87020348141086978e542fcd9661fbf4359e82a`）
- [yzddmr6/onepluspad-2pro-mainline](https://github.com/yzddmr6/onepluspad-2pro-mainline) — SM8750 Mesa 26.2.6 / GNOME 50 开源软件包仓库与同平台参考
- [yzddmr6/android-mainline-port](https://github.com/yzddmr6/android-mainline-port) — Android 设备主线移植方法论
- [shenlei99132/oppo-pad-4-pro-mainline](https://github.com/shenlei99132/oppo-pad-4-pro-mainline) — OPPO Pad 4 Pro 社区移植交叉参考
- [oppo-source/android_kernel_oppo_sm8750](https://github.com/oppo-source/android_kernel_oppo_sm8750) — 原厂开源内核参考
- Linux Kernel、Mesa / Freedreno、libcamera、PipeWire、GNOME 与 KernelSU 开源社区

## 许可协议

除非单个文件头部的 `SPDX-License-Identifier` 另有标注（如设备树的 `BSD-3-Clause`），本仓库源码、内核补丁与脚本均遵循 **GPL-2.0-only** 协议发布，详见 [LICENSE](LICENSE)。

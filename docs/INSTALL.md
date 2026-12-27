# 编译、固件提取与部署指南 / Build & Install Guide

本指南介绍如何为 **OPPO Pad 4 Pro（OPD2409，国行 C.35 / Android 16 / GKI 6.6）** 构建并部署零闪存原生 Ubuntu 26.04.1 LTS + GNOME 50 双系统。

---

## 1. 前置条件

- 设备：**OPPO Pad 4 Pro（`OPD2409` / `OP615CL1`）**，已解锁 Bootloader，并在 ColorOS 上具备 **KernelSU Root** 权限；
- 构建主机：Linux ARM64 或 x86_64 主机（编译内核与 `opd_kexec_load`），以及 Android SDK Build-Tools 35 + JDK 17/21（编译 ColorOS 一键切换 APK）；
- **完整数据备份**：在对 UFS `userdata` 腾出空间划分 `linux_rootfs` 分区前，务必提前备份重要资料。

> ⚠️ **安全边界（务必遵守）**：
> 1. 永远不要刷写或修改 `boot_a`、`init_boot_a`、`vendor_boot_a`、`recovery_a`、`super` 及 B 槽分区；
> 2. 永远不要在 ColorOS 侧以读写模式挂载 `linux_rootfs`（`sda16`），也不要用 ColorOS 自带的旧版 `e2fsck 1.46.6` 扫描 Ubuntu 26.04 的 ext4 分区；
> 3. 解压模块到 Ubuntu 根目录时，请确认不要覆盖 `/lib -> usr/lib` 软链接（推荐解压到 `/usr` 或先校验目标根目录布局）。

---

## 2. 从自己的设备提取所需原厂固件（不包含在本仓库）

由于版权原因，本仓库不分发任何 OPPO / Qualcomm 闭源固件。请在自己的 OPD2409 上（通过 Root ADB 只读读取 `/vendor/firmware`、`/odm/firmware` 等原厂分区）提取以下文件，并放到 Ubuntu 分区的 `/usr/lib/firmware/` 对应路径下：

| 目标路径（Ubuntu `/usr/lib/firmware/` 下） | 用途 | 对应设备原厂来源参考 |
| :--- | :--- | :--- |
| `novatek/nt36536-xn242.bin` | NT36536 触控/手写笔固件 | `/odm/firmware/`（原厂 NT36536 固件） |
| `qcom/sm8750/oppo/opd2409/gen80000_zap.mbn` | Adreno 830 GPU ZAP Shader | `/vendor/firmware/gen80000_zap.mbn`（或对应 zap 签名文件） |
| `qcom/sm8750/oppo/opd2409/adsp.mdt` + `.b*` / `adsp_dtb.mdt` + `.b*` | ADSP（音频 / 电池 / Type-C PD / DP） | `/vendor/firmware_mnt/image/adsp*` |
| `awinic/opd2409/aw88261_acf.bin` | 6× AW88261 扬声器校准参数 | `/odm/firmware/aw88261_acf.bin` |
| `ath12k/WCN7850/hw2.0/`（`amss.bin`、`m3.bin`、`board-2.bin`） | WCN7860 Wi-Fi 7 固件 | `/vendor/firmware_mnt/` 与上游 `linux-firmware` |
| `qca/`（WCN7860 蓝牙 RAM/NVM 固件） | WCN7860 蓝牙固件 | `/vendor/firmware/` 与上游 `linux-firmware` |

---

## 3. 编译 Linux 7.4 内核、模块与设备树（`kernel/`）

脚本 [`kernel/build-kernel.sh`](../kernel/build-kernel.sh) 会自动拉取基线 `yzddmr6/linux-sm8750`（commit `e87020348141086978e542fcd9661fbf4359e82a`），按 [`kernel/patches/series`](../kernel/patches/series) 顺序应用全部 20 个补丁并构建 `Image`、`modules.tar.gz` 与 3 份 DTB：

```bash
# 全量编译（需要 ARM64 静态 busybox 用于打包内置 switch_root initramfs）
BUSYBOX_ARM64=/path/to/busybox-aarch64-static bash kernel/build-kernel.sh

# 仅修改了 DTS 后快速重编 DTB（约 10 秒）
bash kernel/build-kernel.sh --dtb-only
```

构建产物位于 `build/kernel/out/`：
- `Image`（内置最小 BusyBox `switch_root` initramfs，支持 `PARTLABEL=linux_rootfs`、`opd.session=<sec>`、`opd.rescue=1`）
- `opd2409-d1-dock.dtb`（日常全功能：Type-C 拓展坞 USB 3.x + HDMI/DP + 6 扬声器 + 双麦 + 前后双摄 + 双 `SC8547A` 2:1 快充电荷泵 PD/PPS/UFCS/SuperVOOC + `gpi_dma2` `0x1c` 修复）
- `opd2409-d1.dtb`（USB 外设 NCM+ACM 救援模式）
- `opd2409-d1-usbhost.dtb`（备用 USB 2.0 Host 模式）
- `modules.tar.gz`（安装至 Ubuntu 根目录 `/usr/lib/modules/7.4.0-rc2-opd2409-d1/`）

> 💡 若需制作 10 分钟自动回 ColorOS 的安全测试版 `opd2409-d1-dock-session600.dtb`，只需在 `opd2409-d1-dock.dts` 的 `/chosen/bootargs` 末尾追加 `opd.session=600` 后再编一份 DTB 即可。

---

## 4. 编译零闪存 Kexec 加载器（`kexec/`）

```bash
# 1. 编译静态 ARM64 用户态加载器 opd_kexec_load
bash kexec/build-kexec.sh

# 2. 编译匹配你当前 ColorOS GKI 6.6 内核版本的 opd_kexec_gki66.ko
# （KDIR 需指向与平板 `uname -r` 匹配的 Android 16 GKI 6.6 构建目录）
KDIR=/path/to/android16-gki66-out LLVM=1 bash kexec/build-kexec.sh
```

> 💡 **v1.3 版本化 ABI 提示**：`opd_kexec_load` 使用 `OPD_KEXEC_IOC_HARVEST_RAM_V3`（512 段紧凑接口），请务必**成对部署**同一版本编译出的 `opd_kexec_gki66.ko` 与 `opd_kexec_load`（若模块版本过旧会明确报 ABI mismatch 并安全中止）。同时编译模块时请确保 `KDIR` 的 `Module.symvers` 包含 `ktime_get` 符号版本（`kernel/time/timekeeping.o`）。

将以下文件推送到 ColorOS 侧 `/data/adb/opd-ubuntu/`：
- `boot-ubuntu.sh`（`chmod 755`）
- `opd_kexec_gki66.ko`
- `opd_kexec_load`（`chmod 755`）
- `Image`
- `opd2409-d1-dock.dtb`（以及可选的 `opd2409-d1-dock-session600.dtb`、`opd2409-d1.dtb`、`opd2409-d1-rescue.dtb`）

---

## 5. 准备 Ubuntu 26.04.1 LTS + GNOME 50 Rootfs（`desktop/`）

1. 在 UFS `sda` 末尾（从 `userdata` 缩小后）创建 GPT 分区，分区标签设为 **`linux_rootfs`**，格式化为 `ext4`（卷标 `opd2409-ubuntu`）。
2. 部署标准 Ubuntu 26.04.1 LTS ARM64 base + GNOME 50 Wayland 桌面，并添加 SM8750 开源 Mesa 26.2.6 / GNOME 50 APT 源（配合 [`desktop/apt/90-opd2409-sm8750-oss`](../desktop/apt/90-opd2409-sm8750-oss) 与 [`desktop/apt/95-opd2409-no-generic-kernel`](../desktop/apt/95-opd2409-no-generic-kernel) 严格锁定包优先级，避免装入通用内核或覆盖定制 Mesa 驱动）。
3. 将 `modules.tar.gz` 装入 `/usr/lib/modules/`，将第 2 节从本机提取的固件放入 `/usr/lib/firmware/`。
4. 进入 Ubuntu 后，先确保已从 SM8750 开源 APT 源安装 `erhai-sensors`（用于 ADSP 传感器套件，可选但推荐），然后运行一键集成包：

```bash
sudo apt update && sudo apt install -y erhai-sensors
sudo bash desktop/install-desktop-pack.sh <你的Ubuntu用户名>
```

该脚本会自动完成：
- APT 保护规则（含 `erhai-sensors`）与 `msm` 低延迟 GPU 参数（`retire_poll_ms=1`）
- 6× AW88261 扬声器 + WCD939x 双麦克风 + HDMI 音频 UCM2 / PipeWire / WirePlumber 配置
- 前后双摄 `libcamera 0.7` + Adreno 830 GPU SoftISP 调优（`sc1300cs.yaml` / `sc820cs.yaml`）+ GNOME 相机（Snapshot）
- 全宽平板虚拟键盘 + GNOME 50 顶栏开关扩展 + Chrome/Wayland `text-input-v3`
- **ADSP 传感器套件与 4 向自动旋转**（从本机 `PARTLABEL=persist` 只读导入原厂传感器注册表与 OPD2409 `socinfo`，配置实测 `ACCEL_MOUNT_MATRIX`、开机防竞态重试、`opd2409-autorotate` 守护服务以及顶栏 + 控制中心一键开关扩展；首次导入后重启一次即可生效）
- Pogo 键盘 quirks/hwdb、Wi-Fi/蓝牙持久化地址、背光初始化、zram、磁吸合盖休眠（`HandleLidSwitch=suspend`）与隐藏 Android UFS 分区规则

---

## 6. 编译并安装 ColorOS 一键切换 App（`coloros-app/`）

```bash
bash coloros-app/build-apk.sh
# 产物：build/coloros-app/OPD2409-UbuntuSwitcher.apk

adb push build/coloros-app/OPD2409-UbuntuSwitcher.apk /data/local/tmp/
adb shell "su -c 'pm install -r /data/local/tmp/OPD2409-UbuntuSwitcher.apk'"
```

首次点击桌面 **「切换 Ubuntu」**（或下拉通知栏添加「切换 Ubuntu」快捷磁贴）前，请先在 **KernelSU 管理器 → 超级用户** 中授予「切换 Ubuntu」Root 权限。之后即可随时一键切换，弹窗防误触，提供：
- **日常模式（无限时）**：`--dock`
- **安全体验（10 分钟）**：`--dock-session-600`（10 分钟后自动重启回 ColorOS）

---

## 7. 日常切换与应急回退

- **回到 ColorOS**：在 Ubuntu 右上角电源菜单直接点击 **「重启」** 即可干净回到 ColorOS；
- **异常兜底**：任何时候长按物理电源键强制重启，平板都会直接按原厂启动链回到 ColorOS（零闪存修改，永不变砖）；
- **安全测试**：更新内核或 DTB 后，建议先用 `--dock-session-600` 验证一次，确认正常后再切换到日常 `--dock` 模式。

# Native Linux Dual-Boot on OPPO Pad 4 Pro (OPD2409)

> 🌐 **Language**: [简体中文](README.md) | English

Run native **ARM64 Ubuntu 26.04.1 LTS + GNOME 50 Wayland** directly on **OPPO Pad 4 Pro (`OPD2409` / `OP615CL1` / Snapdragon 8 Elite `SM8750P`)** using a **zero-flash GKI 6.6 Kexec dual-boot architecture**.

Android's boot chain (`boot_a`, `init_boot_a`, `vendor_boot_a`, `recovery_a`, `super`, and slot B) is **never modified or flashed**. Rebooting from Ubuntu returns cleanly to stock ColorOS, and a lightweight ColorOS switcher app lets you jump back into Ubuntu with one tap.

https://github.com/user-attachments/assets/00cc976b-f391-44bf-8361-2baf1e8bddab

> 🎬 **Full 1080p Demo Video**: [YouTube](https://youtu.be/JlVJa1KIzBs) · [Bilibili (中文)](https://www.bilibili.com/video/BV1FpSMzPEnW/)

> ⚠️ **Disclaimer**: This project is intended for developers and enthusiasts familiar with unlocked bootloaders, KernelSU root, UFS partitioning, and mainline Linux bring-up. Always back up your personal data before partitioning or running kernel experiments. **No proprietary OPPO, OnePlus, or Qualcomm firmware binaries are distributed in this repository**—users extract the required firmware directly from their own device.

---

## Verified Hardware Matrix

Tested live on retail **OPPO Pad 4 Pro (`OPD2409`, ColorOS C.35 / Android 16 / GKI 6.6.118)** running **Linux 7.4.0-rc2 + Ubuntu 26.04.1 LTS + GNOME 50 Wayland**:

| Subsystem | Hardware | Status | Notes |
| :--- | :--- | :---: | :--- |
| **Dual-Boot Chain** | Zero-flash GKI 6.6 Kexec LKM + Trampoline | ✅ Verified | Zero Android boot partition writes; clean reboot back to ColorOS |
| **One-Tap Launcher** | Native ColorOS App + Quick Settings Tile | ✅ Verified | 17 KiB zero-permission APK (`coloros-app/`); daily `--dock` & 600s safe mode |
| **CPU & RAM** | SM8750P Octa-core + 16 GB LPDDR5X | ✅ Verified | 8-core SMP; **v1.3 compact 512-extent + bounded 2 MiB `Pass B3` Stage-2-safe harvester** achieves **100% budget utilization (`10,080 MiB` harvested, `0 MiB` dropped)** yielding **9.55 GiB usable RAM (`10,013,924 kB` / `9.6Gi`) + 4.80 GiB zram** (14.4 GiB effective), and retains **0-drop** even under 353-extent fragmentation (`9.11 GiB` + 32 MiB CMA) |
| **Storage** | UFS 4.0 | ✅ Verified | Dedicated `PARTLABEL=linux_rootfs` (ext4); udev hides Android UFS partitions from GNOME Files |
| **Display** | 13.2" 3392×2400 @ 120Hz CSOT XN242 DSI + dual KTZ8868 | ✅ Verified | Full 120Hz desktop, smooth backlight control |
| **GPU** | Adreno 830 v2 (`msm` DRM + Mesa 26.2.6) | ✅ Verified | OpenGL ES 3.2 / Vulkan; `retire_poll_ms=1` eliminates ~1s Wayland stall (`glFinish` p50 `~1.18 ms`) |
| **Touch & Stylus** | Novatek NT36536 SPI + Active Stylus | ✅ Verified | 120Hz touch & pen input |
| **Keyboard & Tablet OSK** | Pogo Keyboard + Full-Width GNOME 50 OSK | ✅ Verified | Pogo/BT keyboard quirks + Esc hwdb + top-bar OSK toggle + Chrome Wayland `text-input-v3` |
| **USB-C Dock** | USB 3.x OTG/Host + PD + DisplayPort/HDMI | ✅ Verified | Single-port dock with USB peripherals, external HDMI display, and HDMI audio |
| **Speakers & Mics** | 6× AW88261 Amps + WCD939x Dual Internal Mics + ADSP | ✅ Verified | Custom ALSA UCM2 (`-15 dB` safe speaker gain) + PipeWire stereo mic capture + HDMI audio |
| **Dual Cameras** | Rear 13MP `SC1300CS` (+ `CN3927` AF) + Front 8MP `SC820CS` | ✅ Verified | Resolves ColorOS `gpi_dma2` GPII 1 handoff conflict; libcamera 0.7 + Adreno 830 GPU SoftISP **@ 30 FPS** on both sensors |
| **Wireless** | Qualcomm WCN7860 Wi-Fi 7 & Bluetooth | ✅ Verified | Automatic GICR LPI `/memreserve/` injection; persistent Wi-Fi MAC & BT BDADDR |
| **Battery & Fast Charging** | Dual `SC8547A` 2:1 Charge Pumps + ADSP `pmic-glink` + `qcom_battmgr` + PMK8550 RTC | ✅ Verified | Live-verified **USB-PD / PPS (`9.14V/5A` APDO) dual 2:1 parallel charge-pump fast charging** (CUKTECH PD charger) with live USB/battery NTC thermal protection; **UFCS** & **SuperVOOC** PHY enabled, clean 5V handoff before suspend/reboot |
| **Sensors & 4-Way Auto-Rotate** | ADSP SSC (`bmi3x0` accel/gyro, `stk37600` ALS, `mxg4300` mag) | ✅ Verified | **4-way auto-rotation** (hardware-verified `ACCEL_MOUNT_MATRIX`, top-bar & Quick Settings toggle, suspend/resume recovery) + auto-brightness |
| **Magnetic Cover Sleep** | `gpio-keys` Hall Sensor (`SW_LID`) | ✅ Verified | Magnetic folio close suspends cleanly (pausing ADSP sensor streams); open wakes cleanly |

---

## Repository Structure

- [`kexec/`](kexec/) — Zero-flash Android 16 GKI 6.6 Kexec LKM, AArch64 MMU-off trampoline, dynamic Stage-2-safe RAM harvester (`opd_kexec_load.c`), and launcher (`boot-ubuntu.sh`).
- [`kernel/`](kernel/) — Linux 7.4 (`sm8750`) config fragment, 3 Device Tree sources (`opd2409-d1-dock.dts`, `usbhost`, `rescue`), BusyBox `switch_root` initramfs, 20 ordered patches (`patches/series`), and standalone `build-kernel.sh`.
- [`desktop/`](desktop/) — Ubuntu 26.04.1 LTS + GNOME 50 integration pack: ALSA UCM2 & PipeWire audio, libcamera SoftISP dual-camera setup, full-width OSK & GNOME 50 toggle extension, ADSP sensors & 4-way auto-rotation daemon/toggle (`desktop/sensors/`), Adreno 830 modprobe tuning, udev/libinput/hwdb rules, APT protection pins, and `install-desktop-pack.sh`.
- [`coloros-app/`](coloros-app/) — Lightweight ColorOS switcher APK (`MainActivity` + `UbuntuTileService`) and KernelSU action module fallback.
- [`docs/ARCHITECTURE.md`](docs/ARCHITECTURE.md) — Technical deep dive into every kexec and hardware bring-up fix.
- [`docs/INSTALL.md`](docs/INSTALL.md) — Step-by-step build, firmware extraction (from your own device), partitioning, and installation guide.

---

## Credits & Upstream References

- [yzddmr6/linux-sm8750](https://github.com/yzddmr6/linux-sm8750) (base commit `e87020348141086978e542fcd9661fbf4359e82a`)
- [yzddmr6/onepluspad-2pro-mainline](https://github.com/yzddmr6/onepluspad-2pro-mainline) (SM8750 Mesa 26.2.6 & GNOME 50 open-source APT repository)
- [yzddmr6/android-mainline-port](https://github.com/yzddmr6/android-mainline-port)
- [shenlei99132/oppo-pad-4-pro-mainline](https://github.com/shenlei99132/oppo-pad-4-pro-mainline)
- [oppo-source/android_kernel_oppo_sm8750](https://github.com/oppo-source/android_kernel_oppo_sm8750)

## License

Unless otherwise noted via per-file `SPDX-License-Identifier` headers, this project is licensed under **GPL-2.0-only**. See [LICENSE](LICENSE).

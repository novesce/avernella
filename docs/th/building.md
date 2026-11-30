# การ build การรัน และการดีบัก

[สารบัญ](README.md) · ก่อนหน้า: [ภาพรวม](overview.md) · ถัดไป: [สถาปัตยกรรม](architecture.md)

## สิ่งที่ต้องมี

การ build ต้องใช้ **GNU GCC 12 ขึ้นไป** GNU Make, GNU binutils ที่มีลิงเกอร์ BFD (`ld.bfd`) และ `pkg-config` Makefile ตรวจว่า `$(CC)` เป็น GCC จริง (รัน `$(CC) -v` แล้วหาคำว่า `gcc version`) ถ้าไม่ใช่จะหยุดทันที ไม่รองรับการ build ด้วย Clang แต่ใช้ `clang-format` สำหรับจัดรูปแบบโค้ด

### ไลบรารี

นี่คือแพ็กเกจ `pkg-config` ในตัวแปร `PKGS` ด้านบนของ [Makefile](../../Makefile) ต้องมีครบทุกตัว

| แพ็กเกจ | ใช้ทำอะไร |
| ------- | --------- |
| `sdl2` (แนะนำ sdl2-compat บน SDL3) | หน้าต่าง อินพุต เสียง คลิปบอร์ด |
| `wayland-client` และ `wayland-protocols` พร้อม `wayland-scanner` | ผูกกล่องโต้ตอบ portal กับหน้าต่าง และเปิดหน้าต่างจากไอคอนถาดระบบ |
| `pangocairo` | การวาด (Cairo) และจัดวางข้อความ (Pango) รวมถึงภาษาไทยและอีโมจิ |
| `fontconfig` | ลงทะเบียนฟอนต์ Google Sans ที่แถมมากับแอปตอนเริ่มทำงาน |
| `glib-2.0`, `gio-2.0`, `gio-unix-2.0` | โครงสร้างข้อมูล เธรด D-Bus (tray การแจ้งเตือน portal) |
| `json-c` | ข้อมูลที่มีโครงสร้างทั้งหมด รวมถึงตัวเชื่อม Thrift |
| `libcurl` | HTTPS พร้อม HTTP/2 |
| `libcrypto` (OpenSSL 3) | X25519, P-256, AES, HKDF, RSA และเลขสุ่ม |
| `libqrencode` | วาด QR code สำหรับลงชื่อเข้าใช้และเชิญเพื่อน |
| `libturbojpeg`, `libpng`, `libwebp` | ถอดรหัสรูปภาพ และตัวเข้ารหัส JPEG สำหรับรูปโปรไฟล์ |
| `zlib` | ข้อมูลประกาศการแชร์หน้าจอในสาย และ PNG |
| `opus` | เสียงในการโทร |
| `vpx` | วิดีโอ VP8 ในการโทร |
| `libsrtp2` | มีเดียการโทรที่เข้ารหัส |
| `libpipewire-0.3` | การแชร์หน้าจอ |
| `rnnoise` | การตัดเสียงรบกวนระหว่างโทร |

ส่วนที่เลือกได้ ระบบตรวจหาให้อัตโนมัติ

| ส่วน | แพ็กเกจ | ผลเมื่อไม่มี |
| ---- | ------- | ------------ |
| เบราว์เซอร์ WPE WebKit | `wpe-webkit-2.0 wpe-platform-wayland-2.0` | ไม่มี `avernella-liff` |
| เบราว์เซอร์ WebKitGTK | `webkitgtk-6.0` | ไม่มี `avernella-liff-gtk` ถ้าไม่มีเบราว์เซอร์เลย ลิงก์จะเปิดในเบราว์เซอร์ของระบบ |
| พวงกุญแจของเดสก์ท็อป | `libsecret-1` (Ubuntu ใช้ `libsecret-1-dev`, Fedora ใช้ `libsecret-devel`, Arch ใช้ `libsecret`) | เซสชันที่บันทึกไว้จะไม่มีการป้องกันจากพวงกุญแจของเดสก์ท็อป |
| ตัววาด Vulkan แบบเนทีฟ | `glslangValidator`, `spirv-val`, header ของ Vulkan ที่ประกาศ `VK_EXT_descriptor_heap` และ volk (`/usr/include/volk.c` หรือ `-lvolk`) | ไม่มี `avernella-vulkan.so` แอปจะวาดผ่าน SDL แทน |
| ZBar | `libzbar.so.0` ตอนรัน โหลดด้วย `dlopen` ใน [`qr_scan.c`](../../src/qr_scan.c) | ใช้ **Read QR image** ไม่ได้ |
| เข้ารหัสและถอดรหัส VP8 สำหรับวิดีโอคอลด้วยฮาร์ดแวร์ | header ของ FFmpeg สำหรับ `libavcodec` และ `libavutil` (บน Ubuntu คือ `libavcodec-dev libavutil-dev` และบน Arch คือ `ffmpeg`) | แอปใช้ libvpx บน CPU ตั้ง `CALL_HWCODECS=0` เพื่อปิดการใช้ FFmpeg สำหรับวิดีโอคอล ตัวเลือกเดิม `CALL_HWDECODE=0` ยังใช้ได้ |
| ตัวเข้ารหัส VP8 บน Jetson | บน AArch64 ระบบบิลด์จะตรวจหา `gstreamer-app-1.0` และ `gstreamer-video-1.0` ส่วน Jetson Nano และ TX2 ต้องมีปลั๊กอิน `nvvidconv` และ `nvv4l2vp8enc` ของ JetPack | ตั้ง `CALL_VP8_JETSON=0` เพื่อบิลด์โดยปิดส่วนนี้ |
| เครื่องเล่นวิดีโอในแอป | header ของ `mpv` สำหรับบิลด์ (Ubuntu `libmpv-dev`, Fedora `mpv-devel`, Arch `mpv`) และ `libmpv.so.2` ตอนทำงาน ซึ่งโหลดด้วย `dlopen()` | ไฟล์วิดีโอเปิดในหน้าต่าง `ffplay` แทน รวมถึงเมื่อบิลด์ที่มีเครื่องเล่นทำงานโดยไม่มี `libmpv.so.2` ตั้ง `MEDIA_PLAYER=0` เพื่อบิลด์โดยไม่มีเครื่องเล่น |
| ลูปอีเวนต์ของ worker บน io_uring (ไม่บังคับ) | `liburing` (Ubuntu `liburing-dev`, Fedora `liburing-devel`, Arch `liburing`) ถ้าไม่มี worker จะใช้ `poll()` |
| FFmpeg | โปรแกรม `ffmpeg`, `ffplay`, `ffprobe` | อัดคลิปจากกล้องไม่ได้ และเทสต์การอัดและเครื่องเล่นจะข้ามหรือล้มเหลว ถ้าไม่มีไลบรารีด้านบนก็เล่นวิดีโอไม่ได้ |
| XDG desktop portal | `xdg-desktop-portal` พร้อมแบ็กเอนด์ของเดสก์ท็อป | ตัวเลือกไฟล์แนบ การจับภาพหน้าจอ และการแชร์หน้าจอจะใช้ไม่ได้ |

บน Arch Linux หรือ CachyOS ดูคำสั่ง `pacman` ฉบับเต็มได้ใน README โดยสรุปคือ

```sh
sudo pacman -S --needed gcc binutils make pkgconf sdl2-compat wayland wayland-protocols \
  cairo pango glib2 qrencode zbar json-c curl openssl \
  libjpeg-turbo libpng libwebp opus libsrtp libvpx pipewire rnnoise
sudo pacman -S --needed vulkan-headers volk glslang spirv-tools vulkan-icd-loader   # โมดูล Vulkan
sudo pacman -S --needed wpewebkit webkitgtk-6.0                                     # เบราว์เซอร์ในแอป
sudo pacman -S --needed libsecret                                                   # พวงกุญแจของเดสก์ท็อป
sudo pacman -S --needed xdg-desktop-portal xdg-desktop-portal-xapp ffmpeg           # Cinnamon Wayland และวิดีโอ
sudo pacman -S --needed clang linux-headers xorg-server-xvfb                        # เครื่องมือพัฒนา
```

เลือก backend ของ portal ให้ตรงกับเดสก์ท็อปที่กำลังใช้งาน GNOME ใช้ `xdg-desktop-portal-gnome`, Plasma ใช้ `xdg-desktop-portal-kde` และ Hyprland ใช้ `xdg-desktop-portal-hyprland` ถ้าใช้ Cinnamon Wayland กับ XApp แอปสามารถให้ผู้ใช้เลือกจอภาพแล้วแชร์ผ่าน Muffin ได้

การบันทึกเซสชันในแอปแบบเนทีฟใช้ตัวให้บริการ Secret Service ที่ปลดล็อกแล้ว เช่น GNOME Keyring หรือ KWallet ที่เปิดใช้ Secret Service ส่วน Flatpak ใช้ Secret portal ของเดสก์ท็อปซึ่งแยกกุญแจตามแอป

บนดิสทริบิวชันอื่น ให้ติดตั้งแพ็กเกจสำหรับพัฒนาที่มีชื่อ `pkg-config` ตรงกัน

## การ build

ที่รากของรีโพ

```sh
make            # avernella และ avernella-liff(-gtk) กับ avernella-vulkan.so เมื่อทำได้
make check      # build และรันทุกเทสต์ใน tests/
make bench      # เบนช์มาร์กการวาด
```

ไฟล์ object อยู่ใน `build/` โปรแกรมที่เสร็จแล้วจะถูกย้ายไปที่รากของรีโพ ระบบติดตามการพึ่งพา header ให้อัตโนมัติ (`-MMD -MP`) แก้ header เมื่อไร ไฟล์ที่ include มันจะถูก build ใหม่

GNU Make 4.3 ขึ้นไปจะรันงานพร้อมกันเท่าจำนวน CPU (`nproc`) โดยอัตโนมัติ เพราะ Makefile เติม `-j$(nproc)` ให้ถ้าคุณไม่ได้ระบุจำนวนงาน ใช้ `make -j1` ถ้าต้องการ build ทีละงาน เช่น เพื่ออ่านข้อความแจ้งข้อผิดพลาดตามลำดับ

### target ของ make

| Target | ทำอะไร |
| ------ | ------ |
| `all` (ค่าเริ่มต้น) | build `avernella` และโปรแกรมเสริมทุกตัวที่มี SDK ติดตั้งอยู่ |
| `check` | build ทุกเทสต์ใน `TESTS` แล้วรันทีละตัว หยุดเมื่อเจอตัวแรกที่ล้มเหลว |
| `bench` | build และรัน `build/render-bench` |
| `fuzz` | build ฟัซเซอร์ที่มี sanitizer และอินพุตตั้งต้นลงใน `build-fuzz/` ดู [การฟัซ](testing.md#การฟัซ) |
| `fuzz-run`, `fuzz-run-NAME` | รันทุกฟัซเซอร์หรือตัวเดียวเป็นเวลา `FUZZ_TIME` วินาที (ค่าเริ่มต้น 600) |
| `fuzz-check` | เล่นอินพุตตั้งต้นและ corpus ที่เก็บไว้ของแต่ละฟัซเซอร์ซ้ำหนึ่งรอบ |
| `vulkan-smoke` | เทสต์ตัววาด Vulkan แบบไม่แสดงผลบนจอ ใช้ `VK_VENDOR=<PCI vendor ID>` เช่น `0x10de` (NVIDIA) หรือ `0x1002` (AMD) เพื่อเลือก GPU |
| `vulkan-preview` | เทสต์ตัวนำเสนอ Vulkan ในหน้าต่างจริง ใส่ `VK_PREVIEW_ARGS=--test` สำหรับแบบอัตโนมัติ |
| `format` | จัดรูปแบบซอร์สทั้งหมดด้วย `clang-format` ทับไฟล์เดิม |
| `format-check` | ล้มเหลวถ้ามีซอร์สที่ยังไม่ได้จัดรูปแบบ |
| `checkpatch` | รัน `checkpatch.pl` ของเคอร์เนล Linux กับทุกซอร์ส ทีละไฟล์ |
| `analyze` | รันตัววิเคราะห์โค้ดแบบสถิตของ GCC (`-fanalyzer`) กับซอร์สของโปรแกรมทุกไฟล์แบบขนาน ทำแค่รายงาน และใช้เวลาราว 15 วินาที |
| `install`, `uninstall` | ดูหัวข้อ "การติดตั้ง" ด้านล่าง |
| `clean` | ลบผลลัพธ์จากการ build แต่เก็บ corpus ของการฟัซไว้ `fuzz-clean` ลบ `build-fuzz/` ทั้งหมด |

### ตัวเลือกการ build

ส่งผ่านบรรทัดคำสั่ง เช่น `make DEBUG=1`

| ตัวเลือก | ผล |
| -------- | -- |
| `DEBUG=1` | build แบบ `-Og -g3` ไม่ strip มี frame pointer และ unwind table สำหรับใช้กับ `gdb` ต้องรัน `make clean` ทุกครั้งที่สลับระหว่าง debug กับ release เพราะไฟล์ object ไม่ถูก build ใหม่เมื่อเปลี่ยนแค่แฟล็ก |
| `LIFF_BROWSER=0` | ไม่ build เบราว์เซอร์ทั้งสองตัว |
| `KEYRING=1` / `0` | บังคับให้รองรับพวงกุญแจของเดสก์ท็อป หรือปิดการรองรับ ค่าเริ่มต้น `auto` จะเปิดใช้เมื่อพบ `libsecret-1` |
| `NATIVE_VULKAN=1` / `0` | บังคับให้ต้องมีโมดูล Vulkan หรือไม่ build เลย ค่าเริ่มต้น `auto` จะ build เมื่อพบเครื่องมือ |
| `VOLK_DIR=…`, `VK_HEADERS=…` | build volk จากโค้ดที่ checkout มา หรือใช้ไดเรกทอรี include ของ Vulkan-Headers ที่กำหนด |
| `GLSLANG=…`, `SPIRV_VAL=…` | ตัวคอมไพล์และตัวตรวจ shader ที่จะใช้ |
| `CC=…` | ไดรเวอร์ GCC ตัวอื่น เช่น `gcc-14` หรือ wrapper คอมไพเลอร์ที่ไม่ใช่ GCC จะถูกปฏิเสธ |
| `CFLAGS=…` | แทนแฟล็กการปรับแต่ง (optimization) แฟล็กคำเตือนและแฟล็กความปลอดภัยยังถูกเติมให้เสมอ |
| `HARDEN=…` | แทนแฟล็กคอมไพเลอร์สำหรับป้องกันหน่วยความจำที่อธิบายด้านล่าง `HARDEN=` จะ build โดยไม่มีแฟล็กเหล่านี้ ออบเจกต์ไม่ถูก build ใหม่เมื่อเปลี่ยนแฟล็ก จึงต้องรัน `make clean` ก่อน |
| `PREFIX=…`, `DESTDIR=…` | ตำแหน่งติดตั้ง ดูด้านล่าง |
| `CHECKPATCH=…`, `CLANG_FORMAT=…` | พาธของเครื่องมือตรวจสไตล์ |

### build แบบ release ทำอะไรบ้าง

แฟล็กเริ่มต้นคือ `-Oz -flto -fno-plt -fvisibility=hidden` โดยไม่มี unwind table บวก `-std=c17 -Wall -Wextra -Wpedantic -Wformat=2 -Werror=format-security -fstack-protector-strong -ffunction-sections -fdata-sections -fPIE` ถ้าคอมไพเลอร์รองรับ Makefile จะเพิ่ม `-fstack-clash-protection` และสำหรับ build ที่เปิด optimization และไม่ใช้ AddressSanitizer จะเพิ่ม `-D_FORTIFY_SOURCE=3` (แทนระดับที่ต่ำกว่าจาก environment) ตอนลิงก์ใช้ `-fuse-ld=bfd -pie`, `--gc-sections`, `--as-needed`, RELRO เต็มรูปแบบ, `-z separate-code`, `-z noexecstack` และถ้า toolchain รองรับก็ใช้ `--rosegment` กับ `-z pack-relative-relocs` (glibc 2.36 ขึ้นไป) ผลลัพธ์ถูก strip

Makefile ยังตรวจหาแฟล็กป้องกันหน่วยความจำเหล่านี้ (`HARDEN`) และเติมตัวที่คอมไพเลอร์รับได้ให้กับโปรแกรม โมดูล Vulkan, volk และโปรแกรมเบราว์เซอร์:

- `-fcf-protection=full` บน x86-64: ติดเครื่องหมาย shadow stack และ IBT ซึ่งทำให้ worker รันพร้อม shadow stack ได้ ([การป้องกันหน่วยความจำ](architecture.md#การป้องกันหน่วยความจำ)) บน arm64 ใช้ `-mbranch-protection=standard` (การเซ็นที่อยู่ส่งกลับและ BTI) ซึ่งคอร์รุ่นเก่ารันเป็นคำสั่งว่าง
- `-ftrivial-auto-var-init=zero` (GCC 12): ตัวแปรบนสแตกที่บางเส้นทางลืมตั้งค่าจะเริ่มเป็นศูนย์ แทนที่จะเป็นข้อมูลเก่าที่ค้างอยู่
- `-fstrict-flex-arrays=3` (GCC 13): นับเฉพาะ `[]` เป็น flexible array ทำให้ `_FORTIFY_SOURCE` และ `-Warray-bounds` รู้ขนาดของอาร์เรย์ขนาดตายตัวทุกตัวที่ท้ายโครงสร้าง
- `-fsanitize=bounds-strict -fsanitize-trap=bounds-strict`: ตรวจทุกดัชนีที่ใช้กับอาร์เรย์ที่รู้ขนาด และดัชนีที่เกินขอบเขตจะหยุดโปรเซสด้วย `SIGILL` แบบ trap นี้ไม่ต้องใช้ไลบรารี runtime ของ UBSan และจะถูกเว้นไว้เมื่อ `CFLAGS` หรือ `CPPFLAGS` ขอ sanitizer อยู่แล้ว เพื่อให้ sanitizer นั้นรายงานได้ตามปกติ

มีบางไฟล์ที่ build เพื่อความเร็วแทนขนาด ได้แก่ `ui_pixels.c`, `camera_pixels.c` และ `screencast.c` ใช้ `-O3` เพื่อให้ GCC ทำ vectorize ลูปที่ประมวลผลทีละพิกเซล `screencast.c` ยังได้ `-Wno-pedantic` เพิ่ม เพราะ header ของ PipeWire ใช้ statement expression ของ GNU

### ไฟล์ที่สร้างขึ้นอัตโนมัติ

| ไฟล์ | สร้างจาก | ใช้โดย |
| ---- | -------- | ------ |
| `build/line_build_commit.h` | `git rev-parse HEAD` (7 ตัวแรก) หรือ `unknown commit` | ชื่อหน้าต่างและ **User Settings** (`ui_build_commit()`) เขียนใหม่เฉพาะเมื่อคอมมิตเปลี่ยน |
| `build/avernella_mark.inc`, `build/avernella_welcome.inc` | `data/avernella-mark.png`, `data/avernella-welcome.png` แปลงเป็นไบต์ด้วย `od` | [`ui_logo.c`](../../src/ui_logo.c): ไอคอนหน้าต่าง ไอคอน tray และภาพในหน้าลงชื่อเข้าใช้ |
| `build/ui_uber.vert.spv`, `build/ui_uber.frag.spv`, `build/line_ui_spirv.h` | `src/render/ui_uber.vert` และ `.frag` ผ่าน `glslangValidator` ตรวจด้วย `spirv-val` | shader ที่ฝังในโมดูล Vulkan |

`src/emoji_pack_index.inc` ซึ่งเป็นดัชนีออฟไลน์ของชุดอีโมจิสาธารณะ 45 ชุดของ LINE ถูกเก็บในรีโพ ส่วน `src/emoji_defaults.inc` ถูก git ละไว้ เป็นไฟล์ส่วนตัวที่ใช้เมื่อนิยาม `LINE_PRIVATE_EMOJI_LABELS` เท่านั้น การ build ปกติไม่ใช้

## การรัน

```sh
./avernella
```

ไม่มีตัวเลือกบรรทัดคำสั่งนอกจาก `--help` (`--worker` และ `--worker-password` ใช้ภายใน หน้าต่างใช้เพื่อเริ่ม worker เครือข่าย อย่ารันเอง)

ครั้งแรกจะเห็นหน้าลงชื่อเข้าใช้ เลือก **Sign in with QR code** แล้วสแกนด้วย LINE บนโทรศัพท์ หรือเลือก **Sign in with email** หลังลงชื่อเข้าใช้แล้ว เซสชันจะถูกบันทึก และครั้งต่อไปแอปจะใช้ต่อเองอัตโนมัติ ขั้นตอนลงชื่อเข้าใช้อธิบายไว้ใน [การลงชื่อเข้าใช้](sign-in.md)

เซสชันหนึ่งใช้ได้ทีละ Avernella เดียว เพราะไดเรกทอรีเซสชันถูกล็อกด้วย `flock` หน้าต่างที่สองจะแสดงข้อความ "Another Avernella window is using this session."

### Wayland และ X11

ในเซสชัน Wayland ไคลเอนต์ขอ SDL เป็น `wayland,x11` จึงใช้ Wayland โดยตรงและถอยไปใช้ X11 ถ้าไม่ได้ ตั้ง `SDL_VIDEODRIVER=x11` เพื่อบังคับ X11 บนแล็ปท็อปที่มีสอง GPU โมดูล Vulkan ของ Avernella จะลองใช้ GPU แยกของ NVIDIA ก่อน ตามด้วย GPU แยกยี่ห้ออื่นและกราฟิกในตัวตามลำดับ หากเปิดอุปกรณ์ไม่ได้จะลองตัวถัดไป และยังตรวจว่า GPU นั้นแสดงผลไปที่หน้าต่างได้ ถ้าต้องการใช้ GPU ในตัวเพื่อประหยัดแบตเตอรี่ ให้ตั้ง `AVERNELLA_RENDER_NODE` เป็น render node ของ GPU นั้น หากไดรเวอร์ NVIDIA โหลดอยู่แต่ไม่มี GPU ของ NVIDIA ตัวใดผูกกับไดรเวอร์พร้อมอุปกรณ์แสดงผล เช่นหลัง GPU ของแล็ปท็อปหลุดจากบัส PCI ไดรเวอร์ Vulkan ของ NVIDIA จะค้างรอตลอดไปเมื่อเปิดอุปกรณ์ ในกรณีนี้ Avernella จะตั้ง `VK_LOADER_DRIVERS_DISABLE=*nvidia*` ก่อนเริ่ม Vulkan แล้ววาดด้วย GPU ตัวอื่น ข้อความวิดีโอก็จะไม่ใช้ NVENC และจะพิมพ์เหตุผลหนึ่งบรรทัดทาง standard error หากคุณตั้ง `VK_LOADER_DRIVERS_DISABLE`, `VK_LOADER_DRIVERS_SELECT`, `VK_DRIVER_FILES` หรือ `VK_ICD_FILENAMES` ไว้เอง แอปจะคงค่านั้นไว้ ([`gpu_health.c`](../../src/gpu_health.c)) `LINE_RENDER_LOG=1` จะพิมพ์ชื่ออุปกรณ์ที่เลือก ส่วนเมื่อใช้ตัวเรนเดอร์ของ SDL `SDL_VIDEODRIVER=x11 prime-run ./avernella` จะเลือก GPU ของ NVIDIA ผ่าน X11 หรือ XWayland

## การติดตั้ง

build ด้วยผู้ใช้ปกติก่อน แล้วค่อยติดตั้งด้วย root

```sh
make
sudo make install            # ลงใน /usr/local
sudo make uninstall
make install PREFIX=$HOME/.local     # ติดตั้งเฉพาะผู้ใช้คนเดียว ไม่ต้องใช้ root
```

`make install` คัดลอกไฟล์ดังนี้

| จาก | ไปที่ |
| --- | ----- |
| `avernella` | `$(PREFIX)/bin/avernella` |
| `avernella-vulkan.so`, `avernella-liff`, `avernella-liff-gtk` (ตัวที่มี) | `$(PREFIX)/lib/avernella/` |
| `data/avernella.desktop` | `$(PREFIX)/share/applications/` |
| `data/avernella.png`, `data/avernella-mark.png` | ธีมไอคอน hicolor ขนาด 256 px และ 64 px |
| `data/fonts/GoogleSans.ttf`, `data/fonts/OFL.txt` | `$(PREFIX)/share/avernella/fonts/` |

ตอนรัน ไคลเอนต์หาโปรแกรมเสริมข้าง ๆ ไฟล์ตัวเอง หรือใน `../lib/avernella` เทียบกับตำแหน่งตัวเอง (อ่านจาก `/proc/self/exe`) จึงใช้ `PREFIX` ไหนก็ได้โดยไม่ต้อง build ใหม่ ฟอนต์ก็หาด้วยวิธีเดียวกัน คือใน `data/fonts` ข้างไฟล์โปรแกรมใน build tree หรือใน `../share/avernella/fonts` หลังติดตั้ง ([ฟอนต์ของส่วนติดต่อ](ui.md#ฟอนต์ของส่วนติดต่อ)) รองรับ `DESTDIR` สำหรับทำแพ็กเกจ app ID ของหน้าต่างคือ `avernella` ซึ่งเดสก์ท็อปใช้จับคู่กับไฟล์ `.desktop`

ผู้ใช้ Arch Linux และ CachyOS ติดตั้งแพ็กเกจสำเร็จรูป [avernella-bin](https://aur.archlinux.org/packages/avernella-bin) จาก AUR ได้

บน Fedora ไฟล์ [`packaging/fedora/avernella.spec`](../../packaging/fedora/avernella.spec) บิลด์ RPM ด้วยไลบรารีของ Fedora เอง DNF จึงจัดการ dependency ได้ถูกต้อง เวิร์กโฟลว์ **Build Fedora RPM** ใน `.github/workflows/fedora-rpm.yml` บิลด์ในคอนเทนเนอร์ `fedora:44` และ `fedora:45` ทุกครั้งที่ push และเปิด pull request รันเทสต์ออฟไลน์ที่ระบุใน `%check` ของ spec ติดตั้งแพ็กเกจ ตรวจว่า `ldd /usr/bin/avernella` หาไลบรารีเจอครบ แล้วอัปโหลดไฟล์ `.rpm` เป็น artifact ของเวิร์กโฟลว์ หากต้องการบิลด์เองบน Fedora:

```sh
sudo dnf install rpm-build dnf5-plugins
sudo dnf builddep packaging/fedora/avernella.spec
mkdir -p ~/rpmbuild/SOURCES
git archive --prefix=avernella-0.1/ -o ~/rpmbuild/SOURCES/avernella-0.1.tar.gz HEAD
rpmbuild -bb packaging/fedora/avernella.spec
```

## ตัวแปรสภาพแวดล้อม

การใช้งานปกติไม่ต้องตั้งอะไรเลย ตัวแปรเหล่านี้มีไว้สำหรับดีบัก ปรับแต่ง และทดสอบ

### ข้อความดีบัก

| ตัวแปร | ผล | อ่านใน |
| ------ | -- | ------ |
| `LINE_DEBUG_TIMING=1` | พิมพ์ `line-timing <method> <ms>` สำหรับทุกคำขอไปยัง worker | `handle()` ใน `main.c` |
| `LINE_DEBUG_SYNC=1` | พิมพ์ผลของ long poll แต่ละรอบ: ผลลัพธ์ เวลา จำนวน operation | `live_sync.c` |
| `LINE_DEBUG_SESSION=1` | รายงานการต่ออายุโทเค็นและคำตอบโปรโตคอลที่ถอดรหัสไม่ได้ | `maintain_tokens()` ใน `main.c`, `line_decode_reply()` ใน `thrift.c` |
| `LINE_DEBUG_MEDIA=1` | รายงานขั้นตอนที่ล้มเหลว สถานะการรับส่ง และจำนวนไบต์ของรูปใน Flex หรือ rich message | `flex_asset.c`, `ui_media.c` |
| `LINE_DEBUG_LIFF=1` | รายงานขั้นตอนการโหลดหน้าเว็บและชื่อคำสั่ง bridge ที่รองรับ คำสั่งอื่นจะแสดงเป็น `unsupported` และยอมให้เบราว์เซอร์โหลดหน้า `http://127.0.0.1:<port>/` สำหรับทดสอบในเครื่อง | `liff_browser.c` |
| `LINE_CALL_DEBUG=1` | รายงานการต่อรองการโทร ข้อความควบคุม จำนวนแพ็กเก็ตทุกห้าวินาที และจังหวะที่ได้เฟรมแรก | `call.c`, `camera.c`, `ui_media.c` |
| `LINE_CALL_PDTP_DUMP=<dir>` | เมื่อเปิด `LINE_CALL_DEBUG=1` จะเก็บข้อมูลดิบของสตรีม LINE และ PLANET ในไดเรกทอรีที่สร้างไว้และให้สิทธิ์เฉพาะเจ้าของ (0700) | `call.c` |
| `LINE_RENDER_LOG=1` | บอกว่าเลือกตัววาดตัวไหนและทำไมต้องถอยไปตัวสำรอง | `ui_gpu.c`, `ui_draw.c` |
| `LINE_DEBUG_SANDBOX=1` | พิมพ์ว่าชั้นแซนด์บ็อกซ์และการป้องกันหน่วยความจำชั้นใดทำงานอยู่ ครั้งหนึ่งสำหรับ UI และอีกครั้งสำหรับ worker: `line-sandbox worker no-dump=1 no-new-privs=1 seccomp=1 landlock-net=1 landlock-signal=1 mdwe=1 seal=1(513) shadow-stack=1 memory-tagging=0 heap-wipe=1 guard-pages=1` | `sandbox.c` |
| `LINE_DEBUG_MEMORY=1` | พิมพ์ `line-memory <โปรเซส> <เหตุ> rss=… pss=… pss_anon=… pss_file=… swap=…` จาก `/proc/self/smaps_rollup` ของแต่ละโปรเซสเอง ตอนเริ่ม หลังลดหน่วยความจำ และเมื่อได้รับ `SIGUSR2` (`kill -USR2 <pid>` ซึ่ง worker อ่านผ่าน signalfd เพราะโปรเซสอื่นอ่านหน่วยความจำของมันไม่ได้) ค่า `2` แสดง mapping ใหญ่สุด 30 รายการด้วย | `memory.c` |

### พฤติกรรม

| ตัวแปร | ผล |
| ------ | -- |
| `LINE_EXPERIMENTAL_VIDEO=0` | ปิดวิดีโอคอล (โทรเสียงยังใช้ได้) |
| `LINE_DISABLE_SANDBOX=1` | เริ่ม worker โดยไม่มีแซนด์บ็อกซ์และการป้องกันหน่วยความจำ และ UI ก็ไม่ใช้การป้องกันของตัวเอง เช่นเพื่อต่อ `gdb` หรือ `strace` เข้ากับ worker ถ้าใส่รายชื่อคั่นด้วยจุลภาคจะเว้นเฉพาะชั้นที่ระบุ: `seccomp`, `landlock`, `mdwe`, `seal`, `shstk`, `mte`, `wipe`, `guard` |
| `LINE_DISABLE_UDP_BATCH=1` | ส่งและรับมีเดียของการโทรครั้งละหนึ่งดาตาแกรมต่อ system call แทนการใช้ `sendmmsg`, `recvmmsg` และ `UDP_SEGMENT` |
| `LINE_DISABLE_IO_URING=1` | ให้ลูปหลักของ worker ใช้ `poll()` แทนริง io_uring ที่จำกัดสิทธิ์ |
| `LINE_DISABLE_MEMORY_PRESSURE=1` | ไม่สนใจแรงกดดันหน่วยความจำ (`/proc/pressure/memory`) แคชจะถูกปล่อยเฉพาะเมื่อซ่อนหน้าต่าง |
| `LINE_MALLOC=default` | คงค่าตั้งของ malloc ใน glibc แทน arena เดียวและเกณฑ์ mmap 16 KiB ใช้เปรียบเทียบการใช้หน่วยความจำ |
| `DISABLE_MANGOHUD` | Avernella ตั้งเป็น `1` ตอนเริ่ม layer ของ Vulkan ที่ MangoHud โหลดเองจึงไม่เข้ามาเกี่ยวกับอุปกรณ์ของแอป |
| `LINE_NOISE_SUPPRESSION=0` | ส่งเสียงไมค์ดิบ ไม่ผ่าน RNNoise |
| `LINE_CALL_FEEDBACK=0` | หยุดส่งคำขอส่งวิดีโอซ้ำ receiver report และ REMB ในการโทรแบบตัวต่อตัว เพื่อใช้แก้ปัญหา ([เครือข่ายที่ไม่ดี](calls.md#8-เครือข่ายที่ไม่ดี)) |
| `LINE_CALL_DSCP=0` | ส่งแพ็กเก็ตการโทรโดยไม่ทำเครื่องหมาย DSCP (EF สำหรับเสียง AF41 สำหรับวิดีโอ) |
| `LINE_CALL_ENCODER_THREAD=0` | เข้ารหัสวิดีโอการโทรบนเธรดการโทร แทนเธรด `line-encode` ของตัวเอง |
| `LINE_DISABLE_RX_TIMESTAMPS=1` | จับเวลาแพ็กเก็ตการโทรตอนที่เธรดการโทรอ่าน แทนเวลารับที่เคอร์เนลประทับไว้ |
| `LINE_DISABLE_SEND_QUEUE=1` | หยุดอ่านคิวส่งในเคอร์เนลของซ็อกเก็ตการโทร (`SIOCOUTQ`) เพื่อควบคุมอัตรา |
| `LINE_CALL_VIDEO_KBPS=<n>` | กำหนดบิตเรตการส่งวิดีโอเอง การโทรแบบตัวต่อตัวส่ง HD อย่างน้อย 1500 kbit/s เว้นแต่ตั้งค่านี้ให้ต่ำกว่า |
| `LINE_CAMERA_DEVICE=<path>` | อุปกรณ์กล้อง (ค่าเริ่มต้น `/dev/video0`) |
| `LINE_SHARE_WIDTH`, `LINE_SHARE_HEIGHT`, `LINE_SHARE_FPS`, `LINE_SHARE_KBPS` | เพดานของการจับและเข้ารหัสภาพตอนแชร์หน้าจอ |
| `LINE_SHARE_TRANSPORT=presentation` | ส่งการแชร์หน้าจอเป็น presentation ผ่าน PDTP แบบเนทีฟแทนการส่งในสตรีมวิดีโอ (ทดลอง) |
| `LINE_DISABLE_TRAY=1` | ปิดหน้าต่างแล้วออกจากโปรแกรมทันที แทนการซ่อนไว้ใน tray |
| `LINE_VIDEO_HWDEC=0` | เครื่องเล่นวิดีโอถอดรหัสด้วยซอฟต์แวร์แทน NVDEC หรือ VA-API ค่าอื่นคือรายการตัวถอดรหัสของ mpv เช่น `vaapi-copy` หรือ `nvdec-copy` |
| `LINE_VIDEO_AO=null` | เครื่องเล่นวิดีโอส่งเสียงไปยังเอาต์พุตว่างของ mpv (ใช้ในเทสต์) |
| `LINE_SAVE_DIALOG=builtin` | บันทึกไฟล์ผ่านหน้าต่างเลือกโฟลเดอร์ของ Avernella แทนของเดสก์ท็อป |
| `LINE_REDUCE_MOTION=1` | ปิดแอนิเมชัน (มีผลเหนือการตั้งค่าของเดสก์ท็อป) |
| `AVERNELLA_MAX_FPS=<n>` | จำกัดอัตราการวาดใหม่ เช่น `30` บนเครื่องรุ่นเก่า |

### การเลือกตัววาด

| ตัวแปร | ผล |
| ------ | -- |
| `LINE_DISABLE_GPU=1` | วาดลงพื้นผิวหน้าต่างของ SDL ใช้ libvpx สำหรับภาพวิดีโอคอลทั้งขารับและขาส่ง และเข้ารหัสข้อความวิดีโอด้วยซอฟต์แวร์ |
| `AVERNELLA_VULKAN=sdl` | ข้ามโมดูลเนทีฟ แต่ยังลองตัววาด Vulkan ของ SDL |
| `AVERNELLA_VK_DESCRIPTORS=buffer` | ให้โมดูลเนทีฟใช้ descriptor buffer แทน descriptor heap |
| `AVERNELLA_RENDER_NODE=/dev/dri/renderD128` | เลือก GPU ด้วย DRM render node บนไดรเวอร์ที่เปิดเผยคุณสมบัติ DRM |
| `AVERNELLA_PRESENT_MODE=fifo` | ให้โมดูลเนทีฟนำเสนอแบบ FIFO ธรรมดาบน NVIDIA ด้วย ส่วน `latest` ใช้ FIFO latest ready บนทุกไดรเวอร์ที่รองรับ |
| `SDL_VIDEODRIVER=x11` | บังคับใช้ X11 |

### เบนช์มาร์ก

| ตัวแปร | ผล |
| ------ | -- |
| `LINE_BENCH_VIDEODRIVER=x11` | รัน `render-bench` บน X11 แทนไดรเวอร์ dummy ของ SDL |
| `LINE_BENCH_DAMAGE=1` | เทียบเฟรมบางส่วนเฟรมสุดท้ายกับการวาดใหม่ทั้งจอด้วย |

## การดีบัก

- **คำขอล้มเหลว** ข้อความผิดพลาดจาก worker จะขึ้นที่บรรทัดสถานะด้านบนของแชต รันด้วย `LINE_DEBUG_TIMING=1` เพื่อดูว่าคำขอไหนล้มเหลวหรือช้า ข้อความอย่าง "LINE declined sendMessage (service code 10)" มีหมายเลขข้อผิดพลาดของ LINE เองติดมาด้วย หน้า [พื้นฐานโปรโตคอล](protocol-basics.md) อธิบายรหัสที่พบบ่อย
- **ข้อความมาช้า** รันด้วย `LINE_DEBUG_SYNC=1` ตอนว่าง long poll แต่ละรอบควรใช้เวลาราว 50 วินาที และตอบกลับทันทีเมื่อมีอะไรเกิดขึ้น
- **รูปในการ์ดว่างเปล่า** รันด้วย `LINE_DEBUG_MEDIA=1`
- **UI หรือ worker ตายด้วย `SIGILL` หรือ `SIGSEGV` โดยไม่มีข้อความอื่น** `SIGILL` ในโค้ดของ Avernella เองคือการตรวจขอบเขต: มีดัชนีอาร์เรย์ที่เกินขอบเขต `SIGSEGV` ที่มี `si_code` เป็น `SEGV_CPERR` (`gdb` และ `coredumpctl info` แสดงให้เห็น แม้ worker จะไม่เขียน core dump) คือ shadow stack จับที่อยู่ส่งกลับที่ถูกเขียนทับได้ fault ที่อยู่ถัดจากไบต์สุดท้ายของคำตอบจาก LINE พอดีคือหน้าเฝ้าระวัง ทั้งสามกรณีเป็นบั๊กที่ควรรายงาน `LINE_DISABLE_SANDBOX=shstk,guard` และ build ด้วย `HARDEN=` เอาการตรวจออกเพื่อเปรียบเทียบเท่านั้น ไม่ใช่เพื่อเลี่ยงการล่ม
- **แอป LINE โหลดไม่เสร็จ** รันด้วย `LINE_DEBUG_LIFF=1` แล้วเปิดใหม่ ตรวจสอบว่าการโหลดถึง `committed` และ `finished` หรือยัง และมีคำสั่ง bridge ที่ขึ้นว่า `unsupported` หรือไม่
- **โทรแล้วไม่มีภาพ** รันด้วย `LINE_CALL_DEBUG=1`
- **ไล่โค้ดทีละขั้น** build ด้วย `make clean && make DEBUG=1` หน้าต่างคือโปรเซส `avernella` ส่วน worker เป็นโปรเซสลูกชื่อ `avernella --worker` ให้ attach แยกด้วย `gdb -p $(pgrep -f 'avernella --worker')` เนื่องจาก worker จะจบตามเมื่อโปรเซสแม่ตาย (`PR_SET_PDEATHSIG`) การปิดหน้าต่างจึงทำให้ worker จบด้วย
- **ทดสอบ `avernella-liff` ตัวเดียว** เริ่มมันโดยให้ file descriptor 3 เป็นซ็อกเก็ต `SOCK_SEQPACKET` และส่ง PID ของโปรเซสแม่เป็นอาร์กิวเมนต์แรก ถ้าไม่ระบุแฮชบัญชี เบราว์เซอร์จะใช้โปรไฟล์ชั่วคราว แล้วส่ง datagram `L\tfull\t<url>` ไปหา เมื่อตั้ง `LINE_DEBUG_LIFF=1` มันจะโหลดหน้าจาก `http://127.0.0.1:<port>/` ได้ด้วย หน้าทดสอบในเครื่องที่โหลด LIFF SDK ตัวจริงจึงใช้ทดสอบ bridge ได้
- **เซสชันดูเหมือนเสีย** ออกจากระบบจากในแอป ถ้าทำไม่ได้ ให้ปิดแอปแล้วลบ `~/.local/state/avernella/session.json` จากนั้นลบอุปกรณ์ที่เชื่อมไว้ใน LINE บนโทรศัพท์

## ข้อมูลของคุณอยู่ที่ไหน

| พาธ | เนื้อหา |
| --- | ------- |
| `$XDG_STATE_HOME/avernella/` (ค่าเริ่มต้น `~/.local/state/avernella/`) | `session.json` (โทเค็น MID กุญแจ Letter Sealing ลำดับคำขอ) และ `lists-<sha256 ของ MID>.json` (โฟลเดอร์ โฟลเดอร์ที่เลือกอยู่ หมุด แชตที่ปิดเสียง ปุ่มลัด สวิตช์การแจ้งเตือนและเสียง โหมดลดการเคลื่อนไหว) |
| `$XDG_CONFIG_HOME/avernella/` (ค่าเริ่มต้น `~/.config/avernella/`) | `layout` (ธีมที่เลือก) และภาษาของส่วนติดต่อที่เลือก |
| `$XDG_RUNTIME_DIR/avernella/` | รูปที่วางเพื่อเตรียมส่ง ลบทิ้งหลังใช้ |
| `~/.cache/avernella/liff-profiles/<account-hash>`, `~/.local/share/avernella/liff-profiles/<account-hash>` | แคช HTTP และคุกกี้ของเบราว์เซอร์ในแอป |

รายละเอียดของแต่ละไฟล์อยู่ใน [สถาปัตยกรรม](architecture.md)

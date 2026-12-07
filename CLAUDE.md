# TASK CHO CLAUDE CODE: FIX LỖI `InterruptHookIdle2 failed: Resource busy` TRÊN QNX 10.3.3

## 1. Kết quả chạy thực tế trên BlackBerry Passport (v2)
Toàn bộ các bước chuẩn bị bộ nhớ của `bb10_kexec` v2 đã chạy thành công 100%:
- `OK : MPM2 WDT disabled`
- `OK : WDT @0xf9017000 EN=0`
- `OK : zImage -> phys 0x28000000 (5341064 bytes)`
- `OK : passport.dtb -> phys 0x2a000000 (206912 bytes)`
- `OK : ramdisk.img -> phys 0x2a200000 (1107360 bytes)`
- `OK : initrd 0x02000000-0x0210e5a0 written to /chosen`
- `OK : reloc table & trampoline 380 bytes @phys 0x01d00000, TTB @phys 0x01c00000`
- **Lỗi duy nhất ở bước cuối:** `ERR: InterruptHookIdle2 failed: Resource busy`

## 2. Yêu cầu chỉnh sửa mã nguồn (`src/bb10_kexec.c`) & Biên dịch lại
1. **Nguyên nhân:** Trên QNX Neutrino (BB10 10.3.3), slot duy nhất của `InterruptHookIdle2()` đã bị dịch vụ quản lý nguồn gốc của BB10 chiếm dụng (`EBUSY`).
2. **Giải pháp chuẩn QNX:**
   - Thay thế `InterruptHookIdle2()` bằng **`InterruptAttach()`** (sử dụng `#include <sys/syspage.h>`, lấy ngắt bộ định thời hệ thống `SYSPAGE_ENTRY(qtime)->intr` với hàm `static const struct sigevent *isr_hook(void *area, int id)` chạy trong ngữ cảnh Kernel Supervisor Mode) HOẶC kết hợp gửi IPI/park các nhân phụ `CPU1-3` trước khi gọi `g_tramp(g_ttb, g_entry, g_dtb)`.
   - Chú ý trong bản v2, khai báo `idle_hook` nằm trên 2 dòng (dòng 164-165), cần thay thế trọn vẹn chữ ký hàm và kiểu trả về `NULL` (`const struct sigevent *`).
3. **Biên dịch & Xuất thành phẩm:**
   - Chạy `./build.sh` (dùng toolchain `/mnt/e/BerryCore/toolchain/extracted/gcc-9.3.0-berrycore`) để build sạch không lỗi, sau đó chép đè `build/bb10_kexec` vào `03_SD_READY/boot_android/bb10_kexec`.

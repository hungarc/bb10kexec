# BlackBerry Passport (Q30) kexec SD dual-boot
make check                    # syntax/asm check (no QNX SDK needed)
make kexec QNX_CC=arm-unknown-nto-qnx8.0.0eabi-gcc   # BB10 NDK toolchain
make tools                    # static mount_loop_boot (arm-linux-gnueabihf-gcc)
# put boot.img + system.img in rom_input/, then:
make pack                     # -> output/boot_android/ (7 files)
Copy output/boot_android/ to the SD card root; on the phone (root shell): ./bb10_kexec
Log: kexec_log.txt (QNX side), boot_log.txt (Android side).

"""PlatformIO post-build step: sign firmware.bin for verified updates over BLE.

PlatformIO makes firmware.bin itself and skips ESP-IDF's signing step, so this does what
ESP-IDF's build does with CONFIG_SECURE_SIGNED_APPS (sdkconfig.defaults):
  1. elf2image with --secure-pad-v2 (the signature block goes on its own 4 KB sector),
  2. espsecure sign-data --version 2 with the RSA-3072 key (CONFIG_SECURE_BOOT_SIGNING_KEY,
     ../private/firmware/t2link_signing_key.pem; not in git).
The running firmware accepts an update only with a valid signature by the same key.
  3. espsecure verify-signature against the public key in git (signing/): a build signed
     with any other key fails here, not later on the boat.
"""
import os
import subprocess
import sys

Import("env")  # noqa: F821  (PlatformIO)

KEY = os.path.normpath(os.path.join(env.subst("$PROJECT_DIR"), "..", "private", "firmware", "t2link_signing_key.pem"))  # noqa: F821
PUB = os.path.join(env.subst("$PROJECT_DIR"), "signing", "t2link_signing_key.pub.pem")  # noqa: F821
ESPTOOL_DIR = env.PioPlatform().get_package_dir("tool-esptoolpy")  # noqa: F821


def sign(source, target, env):
    binf = str(target[0])
    elf = binf[:-4] + ".elf"
    if not os.path.isfile(KEY):
        sys.stderr.write(f"\nNo signing key {KEY}\n"
                         "Make one (keep it private, back it up):\n"
                         "  openssl genrsa -out ../private/firmware/t2link_signing_key.pem 3072\n"
                         "A T2 link only accepts updates signed with the key of the firmware it runs.\n")
        env.Exit(1)
    py = env.subst("$PYTHONEXE")
    run_env = dict(os.environ, PYTHONPATH=ESPTOOL_DIR)
    subprocess.check_call([py, "-m", "esptool", "--chip", "esp32s3", "elf2image", "--secure-pad-v2",
                           "--flash-mode", env.subst("${__get_board_flash_mode(__env__)}"),
                           "--flash-freq", env.subst("${__get_board_f_image(__env__)}"),
                           "--flash-size", env.BoardConfig().get("upload.flash_size", "4MB"),
                           "-o", binf + ".unsigned", elf], env=run_env)
    subprocess.check_call([py, "-m", "espsecure", "sign-data", "--version", "2", "--keyfile", KEY,
                           "--output", binf, binf + ".unsigned"], env=run_env)
    os.remove(binf + ".unsigned")
    if subprocess.call([py, "-m", "espsecure", "verify-signature", "--version", "2", "--keyfile", PUB, binf],
                       env=run_env) != 0:
        os.remove(binf)
        sys.stderr.write(f"\n{os.path.basename(KEY)} is not the project's key ({PUB}):\n"
                         "T2 links in the field would refuse this firmware. Nothing was kept.\n")
        env.Exit(1)
    print(f"signed {os.path.basename(binf)} with {os.path.basename(KEY)}, verified against signing/")


env.AddPostAction("$BUILD_DIR/${PROGNAME}.bin", sign)  # noqa: F821

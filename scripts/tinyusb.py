"""Builds TinyUSB with only the serial console instead of the framework's prebuilt library.

The prebuilt libarduino_tinyusb.a has every USB class enabled and reserves ~31 KB of static RAM.
The library built here defines the same symbols and is linked before it, so the linker never pulls
the prebuilt objects.
The sources must match the headers of the framework (see "tinyusb" in the versions.txt of
framework-arduinoespressif32-libs).
"""

from os.path import join

Import("env")  # noqa: F821

SRC = join("$PROJECT_DIR", "third_party", "tinyusb")
PREBUILT = "-larduino_tinyusb"


def build(env):
    libs = env.PioPlatform().get_package_dir("framework-arduinoespressif32-libs")
    headers = join(libs, env.BoardConfig().get("build.mcu"), "include", "arduino_tinyusb", "tinyusb", "src")
    usb = env.Clone()
    usb.Append(
        CPPDEFINES=[("CFG_TUSB_CONFIG_FILE", '\\"tusb_config_console.h\\"')],
        CPPPATH=[env.subst(SRC)] + [join(headers, d) for d in ("common", "class/cdc", "portable/synopsys/dwc2")],
        CCFLAGS=["-w"],
    )
    lib = usb.BuildLibrary(join("$BUILD_DIR", "tinyusb"), SRC)

    # Directly before the prebuilt library: later is too late, and at the start of the list
    # nothing needs these symbols yet, so the linker would skip it.
    link = list(env["LIBS"])
    position = [str(entry) for entry in link].index(PREBUILT)  # ValueError: framework changed
    env.Replace(LIBS=link[:position] + [lib] + link[position:])


build(env)  # noqa: F821

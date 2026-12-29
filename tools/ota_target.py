# PlatformIO extra script: adds `pio run -t ota`, which builds and sends firmware.bin over Wi-Fi (tools/ota_upload.py).
Import("env")  # noqa: F821 (provided by PlatformIO)

env.AddCustomTarget(  # noqa: F821
    name="ota",
    dependencies="$BUILD_DIR/${PROGNAME}.bin",
    actions='"$PYTHONEXE" "$PROJECT_DIR/../tools/ota_upload.py" "$BUILD_DIR/${PROGNAME}.bin"',
    title="OTA",
    description="Build and send the firmware to the panel over Wi-Fi",
)

# LAN9252 slave on KickOS (Freedom K64F)

`freedom_slave` is the slave of the [NuttX example](../nuttx), with the same EEPROM and object dictionary. It drives
the SPI bus of the LAN9252. Counters replace the values of the accelerometer, and the LEDs are not driven.

The chip select of the LAN9252 shall be on D9 (PTC4), as on the EasyCAT shield.

## Build and flash

Build and install the KickOS package of `frdmk64f` as for the [master example](../../../../master/kickos/README.md).
Then, from this directory:

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DCMAKE_PREFIX_PATH=<prefix> \
    -DCMAKE_TOOLCHAIN_FILE=<prefix>/lib/cmake/KickOS/toolchain-arm-none-eabi.cmake
cmake --build build
FLASH_IMAGE=$PWD/build/freedom_slave.hex <kickos>/tools/flash.sh frdmk64f
```

## Composition

`systems/frdmk64f.yaml` gives the program the SPI controller, and the GPIO port of the chip select. `accepts` lists what
the chip cannot isolate: any task can reach these two while the program uses them.

# EtherCAT master on KickOS

This directory builds the [easycat example](../easycat), from the same source as on Linux, for a board that runs KickOS.
The program drives the Ethernet port of the board itself. It brings all the slaves of the bus to OP, exchanges their
process data, and prints their inputs.

It builds for the boards `frdmk64f` and `xmc4800-relax`. The image takes 615 KB of flash, about 400 KB of it for
`iostream` and `argparse`.

## Build

Build and install the [KickOS](https://github.com/leducp/KickOS) package of the board first, in a shell where the
`kickos-toolchain.sh` of its toolchain is sourced:

```bash
cmake --preset frdmk64f -S <kickos> -B <kickos-build>
cmake --build <kickos-build>
cmake --install <kickos-build> --prefix <prefix>
```

Then, from this directory, get `argparse` with Conan and build the example:

```bash
conan install --requires=argparse/3.2 -g CMakeDeps -of build/conan
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DCMAKE_PREFIX_PATH="<prefix>;$PWD/build/conan" \
    -DCMAKE_TOOLCHAIN_FILE=<prefix>/lib/cmake/KickOS/toolchain-arm-none-eabi.cmake
cmake --build build
```

## Flash

```bash
FLASH_IMAGE=$PWD/build/easycat_example.hex <kickos>/tools/flash.sh frdmk64f
```

The program prints on the console of the board, at 115200 bauds. It prints the inputs at each cycle and waits for the
console, so a cycle takes longer than the 1 ms of its timer.

## Composition

`systems/<board>.yaml` says what the program may use:

- `args`: its command line. `--timeout` is the time a slave has to answer during the initialization.
- `devices` and `dma`: the Ethernet controller, and the memory for its frames.
- `watches`: the interrupts of the port, which wake the master when a frame comes.
- `accepts`: what the chip cannot isolate. The Ethernet controller writes to the memory by itself.
- `heap` and `stack`: the memory of the program. It needs about 42 KB of heap with one slave, and 3 KB for each other
  one.

`open()` waits up to 5 seconds for the link. Without a link the program goes on, as on Linux, and finds no slave.

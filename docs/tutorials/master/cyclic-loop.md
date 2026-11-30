# Run a cyclic loop

!!! info "EtherCAT refresher"
    Basics: [Process data](../../developer-guide/ethercat/process-data.md). [Poster][etg-poster] → *SM and FMMU*, and
    the datagram examples in *Frame processing and examples*. Details: [ETG.1000][etg1000].4.

!!! abstract "TL;DR"
    A `Timer` wakes the loop every millisecond. Each cycle queues a read and a write of the
    process data, sends them in one frame, waits for the frame to return, then runs your
    logic on the new inputs.

## Before you start

This page continues [Reach OP](operational.md): the program brings the board to OP the same
way, then starts the loop.

```mermaid
flowchart LR
    tick["wait_next_tick()"] --> queue["sendLogicalRead()<br/>sendLogicalWrite()"]
    queue --> send["finalizeDatagrams()"]
    send --> recv["processAwaitingFrames()"]
    recv --> logic["Your logic<br/>inputs to outputs"]
    logic --> tick
```

## 1. Describe the process data

```cpp
--8<-- "examples/master/tutorial/cyclic.cc:layout"
```

The fields follow the order of the board's PDO mapping, as defined in its ESI file. Neither
struct has padding, so their sizes match the mapped sizes: 12 bytes and 3 bytes.

## 2. Point the structs at the process image

```cpp
--8<-- "examples/master/tutorial/cyclic.cc:bind"
```

- Check the sizes before casting: other slaves may use a different layout.
- `in` and `out` point into `iomap`. The loop reads from and writes to them directly.

## 3. Write the loop

```cpp
--8<-- "examples/master/tutorial/cyclic.cc:loop"
```

- `Timer` keeps a fixed schedule: a late cycle does not shift later cycles.
- `sendLogicalRead()` and `sendLogicalWrite()` only queue datagrams. `finalizeDatagrams()`
  sends them, here in a single frame. `processAwaitingFrames()` waits for the frame, copies
  the inputs into `iomap`, and calls the error callback for each failed datagram.
- `sendLogicalWrite()` copies the outputs when it queues the datagram. Outputs that your
  logic sets in one cycle leave with the next cycle's frame.
- The callback counts lost datagrams instead of throwing, so one lost frame does not stop
  the machine. Decide how many consecutive losses your application tolerates.

## Run it

```bash
./build/examples/master/tutorial/tutorial_cyclic -i tap:client
```

```text
Opening nominal interface:   tap_nominal
Opening redundant interface: None
OP reached
cycle  1000  accel  17476  17476  17476  LED 255 255 255  lost 0
cycle  2000  accel  21845  21845  21845  LED 255 255 255  lost 0
cycle  3000  accel  26214  26214  26214  LED 255 255 255  lost 0
cycle  4000  accel  30583  30583  30583  LED 255 255 255  lost 0
cycle  5000  accel -30584 -30584 -30584  LED   0   0   0  lost 0
cycle  6000  accel -26215 -26215 -26215  LED   0   0   0  lost 0
...
```

The simulator raises every input byte every 1000 frames. The readings climb, wrap around to
negative values, and the LEDs switch off. Your numbers will differ because the ramp keeps
running between programs.

!!! tip "Keep the period steady"
    This loop runs at normal priority, so a busy system can delay a cycle. To keep a steady
    period, give the loop thread real-time priority and its own CPU core. See
    [Performance](../../user-guide/realtime.md).

## Recap

| You did | With |
|---|---|
| Gave the process data a type | structs, `Slave::input`, `Slave::output` |
| Ran a fixed-period loop | `Timer`, `wait_next_tick()` |
| Exchanged process data in one frame per cycle | `sendLogicalRead()`, `sendLogicalWrite()`, `finalizeDatagrams()`, `processAwaitingFrames()` |
| Tolerated lost frames | the error callback |

Next: [Use the mailbox](mailbox.md).

For how the bus batches datagrams and what happens to a late frame, see
[The cyclic loop](../../developer-guide/architecture/master.md#the-cyclic-loop) and
[Transport](../../developer-guide/architecture/transport.md).

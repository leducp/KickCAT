# Reach OP

!!! info "EtherCAT refresher"
    Basics: [The EtherCAT state machine](../../developer-guide/ethercat/state-machine.md) and
    [Process data](../../developer-guide/ethercat/process-data.md). [Poster][etg-poster] → *ESM* and *Process data*.
    Details: [ETG.1000][etg1000].6.

!!! abstract "TL;DR"
    `createMapping()` lays out the process data of every slave in one buffer. You then request
    SAFE-OP, write valid outputs, and request OP while process data keeps flowing.

## Before you start

This page continues [Discover the bus](discover.md): the program connects and calls `init()`
the same way, leaving the slaves in PRE-OP.

```mermaid
flowchart LR
    pre["PRE-OP"] -->|"createMapping()"| mapped["PRE-OP<br/>process data mapped"]
    mapped -->|"requestState(SAFE_OP)"| safe["SAFE-OP<br/>inputs flow"]
    safe -->|"write outputs<br/>requestState(OPERATIONAL)"| op["OP<br/>inputs and outputs flow"]
```

## 1. Map the process data

```cpp
--8<-- "examples/master/tutorial/operational.cc:mapping"
```

- `iomap` is the process image. Your application owns it; the bus never allocates it.
- `createMapping()` reads each slave's PDO mapping, over CoE or from its EEPROM, and
  programs the FMMUs. It throws if `iomap` is too small.
- `slave.input` and `slave.output` point into `iomap`. `bsize` gives their size in bytes.

## 2. Exchange process data during startup

```cpp
--8<-- "examples/master/tutorial/operational.cc:exchange"
```

`processDataRead()` and `processDataWrite()` each send one datagram and wait for a reply.
They suit startup; [Run a cyclic loop](cyclic-loop.md) uses faster calls.

## 3. Request SAFE-OP

```cpp
--8<-- "examples/master/tutorial/operational.cc:safe_op"
```

`requestState()` asks every slave to change state. `waitForState()` polls their AL status
until they all reach the requested state, and throws if the timeout expires. In SAFE-OP, the
slaves send inputs and keep their outputs in a safe state.

## 4. Write valid outputs, then request OP

```cpp
--8<-- "examples/master/tutorial/operational.cc:op"
```

- A slave enters OP only after it receives valid outputs. The program writes zeros, which
  turn the LED off, and sends them first.
- `waitForState()` calls `exchange` on each poll, so the outputs keep reaching the slaves
  while they change state.

## 5. Handle a refusal

```cpp
--8<-- "examples/master/tutorial/operational.cc:errors"
```

The steps above run inside a `try` block. If a slave refuses a state, it reports an AL status
code, which `waitForState()` throws as an `ErrorAL`. `ALStatus_to_string()` gives its meaning,
such as an invalid SyncManager configuration.

## Run it

```bash
./build/examples/master/tutorial/tutorial_operational -i tap:client
```

```text
Opening nominal interface:   tap_nominal
Opening redundant interface: None
Found 1 slave(s)
1001  inputs 12 byte(s), outputs 3 byte(s)
SAFE-OP reached
OP reached
```

The 12 input bytes hold the board's accelerometer and magnetometer readings. The 3 output
bytes set its LED.

!!! note "When the program exits"
    The slaves stop receiving process data. When the watchdog set by `init()` expires, they
    drop back to SAFE-OP. The next tutorial keeps them in OP with a loop.

## Recap

| You did | With |
|---|---|
| Laid out the process image | `Bus::createMapping()`, `Slave::input`, `Slave::output` |
| Exchanged process data during startup | `processDataRead()`, `processDataWrite()` |
| Brought every slave to OP | `requestState()`, `waitForState()` |
| Reported a refused transition | `ErrorAL`, `ALStatus_to_string()` |

Next: [Run a cyclic loop](cyclic-loop.md).

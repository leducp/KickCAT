# Use the mailbox

!!! info "EtherCAT refresher"
    Basics: [Mailboxes: CoE and FoE](../../developer-guide/ethercat/mailboxes.md). [Poster][etg-poster] → *CoE*, and
    the datagram examples in *Frame processing and examples*. Details: [ETG.1000][etg1000].6.

!!! abstract "TL;DR"
    Outside the loop, `readSDO()` and `writeSDO()` block until the slave answers. Inside the
    loop, you create a request on the slave's mailbox, let a `MailboxSequencer` advance it
    one step per cycle, and check its status.

## Before you start

This page continues [Run a cyclic loop](cyclic-loop.md). The program uses the mailbox twice:
once in PRE-OP, before `createMapping()`, and again in OP, inside the loop.

## 1. Read an object

```cpp
--8<-- "examples/master/tutorial/mailbox.cc:read"
```

- 0x1C13 lists the PDOs assigned to the inputs. Subindex 1 holds the first PDO.
- `Bus::Access::PARTIAL` reads one subindex. `size` holds the buffer size on entry and the
  number of bytes received on return.
- `readSDO()` blocks until the slave answers or throws after its timeout, which is 1 s by
  default.

## 2. Read a whole object

```cpp
--8<-- "examples/master/tutorial/mailbox.cc:mapping"
```

- `EMULATE_COMPLETE` reads subindex 0 to get the number of entries, then reads each entry and
  packs them into `entries`. It works with slaves that do not support complete access.
  `COMPLETE` reads the whole object in one request.
- Each mapping entry packs an index, a subindex and a size in bits. `createMapping()` reads
  these same objects to lay out the process image.

## 3. Handle a refusal

```cpp
--8<-- "examples/master/tutorial/mailbox.cc:abort"
```

0x6000 is a sensor reading, so it is read-only. The slave responds with an SDO abort code,
and `writeSDO()` throws it as an `ErrorCoE`. `CoE::SDO::abort_to_str()` gives its meaning.

## 4. Create a request for the loop

```cpp
--8<-- "examples/master/tutorial/mailbox.cc:async"
```

- `createSDO()` queues a request on the slave's mailbox and returns at once. `false` means
  no complete access, `UPLOAD` means a read, and the last argument sets the timeout.
- `MailboxSequencer` advances the mailbox traffic one step per call:

```mermaid
flowchart LR
    rc["Check for a reply"] --> r["Read the reply"]
    r --> wc["Check for space"]
    wc --> w["Send the next request"]
    w --> rc
```

## 5. Advance it in the loop

```cpp
--8<-- "examples/master/tutorial/mailbox.cc:loop"
```

- `sequencer.step()` queues its datagram alongside the process data, so the mailbox traffic
  travels in the same frame.
- The request is done when its status leaves `RUNNING`: `SUCCESS`, `TIMEDOUT`, or an error
  code.

## Run it

```bash
./build/examples/master/tutorial/tutorial_mailbox -i tap:client
```

```text
Opening nominal interface:   tap_nominal
Opening redundant interface: None
0x1C13:01  inputs use PDO 0x1a00
0x1a00     maps 0x6000:00/16 0x6001:00/16 0x6002:00/16 0x6003:00/16 0x6004:00/16 0x6005:00/16
0x6000:00  write refused: Attempt to write a read only object
OP reached
cycle    6  0x1018:04  serial number 0xcafedeca
1000 cycles done, 0 datagram(s) lost
```

- The inputs PDO maps six 16-bit values: the accelerometer and magnetometer readings shown in
  [Run a cyclic loop](cyclic-loop.md#1-describe-the-process-data).
- The answer arrives at cycle 6. The sequencer takes four steps to send the request and two
  more to read the reply.

!!! tip "Files"
    `readFoE()` and `writeFoE()` transfer files the same way as `readSDO()` and `writeSDO()`.
    FoE support is experimental.

## Recap

| You did | With |
|---|---|
| Read objects and tried a write in PRE-OP | `readSDO()`, `writeSDO()`, `Bus::Access` |
| Handled a refused request | `ErrorCoE`, `CoE::SDO::abort_to_str()` |
| Sent a request without blocking the loop | `Slave::mailbox.createSDO()`, `MailboxSequencer` |

## Where to go next

- Run several slaves or break a cable: [Simulation](../../user-guide/simulation.md).
- Run the programs on a board: [Hardware](../../user-guide/hardware.md).
- See how messages, the sequencer and the slave side fit together:
  [Mailboxes in KickCAT](../../developer-guide/architecture/mailboxes.md).

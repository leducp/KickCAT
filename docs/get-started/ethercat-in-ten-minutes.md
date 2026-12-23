# EtherCAT in ten minutes

!!! abstract "TL;DR"
    - One computer, the master, sends a frame through every device on the network. Each device
      takes its commands and adds its measurements as the frame passes.
    - This page follows one frame through one board, then shows what must happen before the
      first one.
    - It introduces each term you need to read the ETG [poster][etg-poster] and the rest of
      these docs.

## The setup

A computer controls a board with a light and two motion sensors. Every millisecond, it sets
the color of the light and reads the sensors.

- The computer is the **master**. It uses an ordinary Ethernet port.
- The board is a **slave**. A machine often has dozens of them, wired one after the other.
- Data from the master to a slave is an **output**: here, 3 bytes for red, green and blue.
- Data from a slave to the master is an **input**: here, 12 bytes of sensor values.
- One exchange of all outputs and inputs is a **cycle**. The data it carries is the **process
  data**.

The board is a Freedom K64F, the example used throughout these docs.

## One cycle, step by step

```mermaid
flowchart LR
    M["Master"] -->|"1. frame with the colors"| E["Slave chip<br/>(ESC)"]
    E <-->|"2. copy"| R["Shared memory"]
    R <-->|"3. read and write"| A["Slave program"]
    E -->|"4. frame with the sensor values"| M
```

### 1. The master sends a frame

Only the master starts an exchange. It sends one Ethernet **frame**, which holds one or more
**datagrams**. A datagram is one request: a command, an address, some data, and a counter
that starts at 0.

Our datagram uses the command **LRW**, a *logical read-write*. It carries 12 bytes, which the
outputs and the inputs share:

| Bytes | On the way out | On the way back |
|---|---|---|
| 0 to 2 | Red, green, blue | Sensor values |
| 3 to 11 | Unused | Sensor values |

With more slaves, the same datagram gets longer. Each slave has its own range of bytes, so
one frame can serve the whole machine.

### 2. The slave's chip handles the frame as it passes

Each slave has dedicated hardware, the **ESC**. It is a separate chip on this board, and part
of the microcontroller on others. It does not store the frame and answer later: it reads and
changes the bytes while they pass on to the next slave. The last slave sends the frame back
along the same cables.

The address in the datagram is *logical*: it belongs to a space that the master shares out
between the slaves, not to the memory of one chip. In each ESC, an **FMMU** translates a
range of logical addresses into the chip's own memory. The board uses two:

- one copies the 3 color bytes from the frame into the memory
- one copies the 12 sensor bytes from the memory into the frame, once the colors are out

### 3. The slave's program uses the shared memory

The light and the sensors are driven by a program on a microcontroller. It runs at its own
pace, and it reaches the ESC's memory through a link called the **PDI**, an SPI bus on this
board.

The frame and the program can therefore use the memory at the same moment. A **SyncManager**
guards each area, so that neither side ever sees half-written data. For process data it keeps
three buffers: the writer always has a free one, and the reader gets the latest complete one.

### 4. The master checks the result

Each slave adds to the datagram's counter, the working counter or **WKC**, when it has done
its part. For an LRW, giving its inputs adds 1 and taking its outputs adds 2, so our board
adds 3.

The master knows which total to expect. If it gets less, a slave is missing or not ready, and
the inputs of this cycle cannot be trusted.

## Before the first cycle

At power-on, the master knows nothing about the board, and the board must not act on unchecked
commands. The slave moves through **states**, one at a time. The master requests each state,
and the slave accepts or refuses.

| State | What works | What the master does in it |
|---|---|---|
| **INIT** | Nothing yet | Counts the slaves, gives each one an address, reads its identity |
| **PRE-OP** | Messages | Chooses the process data, sets up the SyncManagers and FMMUs |
| **SAFE-OP** | Messages and inputs | Starts the cycle and sends valid outputs |
| **OP** | Everything | Runs the machine |

The light follows the master only in OP. If the master stops sending outputs, a **watchdog**
expires and the slave returns to SAFE-OP, with its outputs in a safe state.

The identity comes from a small memory on the board, the EEPROM. Its content is called the
**SII**.

## What else is on the wire

- **Messages.** Settings, error reports and files do not belong in every cycle. They travel
  through a **mailbox**, when needed. The most common protocol is **CoE**: it reads and writes
  the numbered entries of the slave's **object dictionary**. Some of these entries, the
  **PDOs**, list the values that make up the process data.
- **Time.** A frame reaches each slave at a slightly different moment. With distributed
  clocks, or **DC**, the slaves share one time and can all act at the same instant.

## Now open the poster

The [poster][etg-poster] says *MainDevice* for master and *SubDevice* for slave. Read its
panels in this order:

1. *Frame processing and examples*: *Datagram example 3* is the cycle you just followed.
2. *SM and FMMU*: how a frame reaches the memory.
3. *ESM*: the states, with what the master writes at each step.
4. *Process data* and *Terminology*: PDOs, and who calls what an input.

Leave *CoE*, *DC unit and synchronization* and *SubDevice structure and ESC* until you need
them.

## Next

- Exchange the same data with an emulated board: [Your first bus](first-bus.md).
- Write your own master: [Tutorials](../tutorials/index.md).
- One topic at a time, in more depth: [EtherCAT basics](../developer-guide/ethercat/index.md).

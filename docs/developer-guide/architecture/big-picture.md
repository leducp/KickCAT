# The big picture

!!! abstract "TL;DR"
    - The `kickcat` library contains the master, the slave stack and their shared protocol
      code, all built on a thin platform layer.
    - The master and the slave stack use a few small interfaces to reach hardware. Swap
      the implementations behind them, and the same code runs on a network card, in one
      process, or against a separate simulator.
    - Your application owns the loop, thread and memory. The stack runs only when you call
      it.

## The layers

```mermaid
flowchart TB
    subgraph app["Your code"]
        mapp["Master application"]
        sapp["Slave firmware"]
    end
    master["Master stack<br/>Bus, Link"]
    slave["Slave stack<br/>slave::Slave, ESM, PDO"]
    shared["Shared protocol code<br/>frames, mailbox messages, CoE, FoE, SII, ESI"]
    platform["Platform layer<br/>time, threads, raw sockets, SPI drivers"]
    mapp --> master
    sapp --> slave
    master --> shared
    slave --> shared
    shared --> platform
```

| Layer | What it does | Where |
|---|---|---|
| Master stack | Startup, process data, mailboxes, distributed clocks, redundancy | `lib/master/` |
| Slave stack | State machine, process data, mailbox handlers, ESC drivers | `lib/slave/` |
| Shared protocol code | Frames and datagrams, mailbox messages, CoE and FoE definitions, the object dictionary, the SII, ESI and ENI parsers | `lib/include/kickcat/`, `lib/src/` |
| Platform layer | Time, timers, threads and shared memory; raw sockets and SPI drivers for each OS | `lib/src/OS/`, `lib/slave/driver/` |
| Emulation | A software ESC and network, the loopback and shared-memory sockets, and slaves built from JSON files | `lib/slave/`, `lib/include/kickcat/`, `lib/simulation/` |

Everything builds into the `kickcat` library, except the simulation helpers, which build into
`kickcat_simulation`. The KickOS build leaves the master out.

## The swappable boundaries

```mermaid
flowchart TB
    subgraph master["Master"]
        direction LR
        bus["Bus"] --> link(["AbstractLink"]) --> sock(["AbstractSocket"])
    end
    subgraph slave["Slave"]
        direction LR
        ss["slave::Slave"] --> esc(["AbstractESC"]) --> spi(["AbstractSPI"])
    end
    master ~~~ slave
```

The rounded boxes represent interfaces. The code above them is the same on every target.

| Interface | Used by | Implementations | Test double | Implement it to |
|---|---|---|---|---|
| `AbstractSocket` | `Link` | `Socket` for each OS, `XdpSocket`, `TapSocket`, `LoopbackSocket`, `SocketNull` | `MockSocket` | add a transport |
| `AbstractLink` | `Bus` | `Link` | `MockLink` | test the `Bus` alone |
| `AbstractESC` | `slave::Slave`, `PDO`, the slave mailbox | `Lan9252`, `XMC4800`, `EmulatedESC` | `MockESC` | support a new ESC |
| `AbstractSPI` | `Lan9252` | SPI drivers for NuttX, the Raspberry Pi and KickOS | `MockSPI` | support a new board |
| `AbstractEmulatedEEPROM` | an ESC without an EEPROM chip | `XMC4800EEPROM` | | keep the SII in flash |
| `FoE::AbstractStorage` | the slave's FoE handler | `sim::DirectoryStorage` | `MemoryStorage` | serve files, for instance from flash |
| `AbstractDiagSocket` | `Gateway` | `UdpDiagSocket` | `MockDiagSocket` | carry mailbox gateway requests |
| OS layer | everything | one set of sources for each OS, chosen by CMake | a test clock | port to a new OS |

## The same code, three setups

```mermaid
flowchart LR
    master["Master application<br/>Bus, Link"]
    nic["Socket"] --> board["Board<br/>Lan9252 or XMC4800"]
    loop["LoopbackSocket"] --> emu1["EmulatedESC<br/>in the same process"]
    tap["TapSocket"] --> emu2["network_simulator<br/>EmulatedESC"]
    master --> nic
    master --> loop
    master --> tap
```

| Setup | Master socket | Slave ESC | Try it with |
|---|---|---|---|
| Hardware | `Socket` on a network card, or `XdpSocket` | `Lan9252` or `XMC4800` on a KickCAT board; any ESC in a third-party slave | [Hardware](../../user-guide/hardware.md) |
| One process | `LoopbackSocket` | `EmulatedESC` | [Your first bus](../../get-started/first-bus.md) |
| Two processes | `TapSocket` (`tap:client`) | `EmulatedESC` in `network_simulator` | [Simulation](../../user-guide/simulation.md) |

The master works the same way with slaves from any vendor. A KickCAT slave runs the same
`slave::Slave` stack in all three setups.

## Where to go next

- Why KickCAT is built this way: [Principles](principles.md).
- Where each part lives: [A map of the code](code-map.md).
- A reading path for your task: the [Developer guide overview](../index.md).

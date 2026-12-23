# A map of the code

!!! abstract "TL;DR"
    - Everything builds into one library, `kickcat`, plus `kickcat_simulation` for the
      simulator.
    - Every part puts its headers under a `kickcat/` include directory. The source
      directory identifies which part a header belongs to; the include path does not.
    - Some names appear several times, such as `Slave`, `Mailbox` and `Link`.

## Build targets

| Target | Contents | Built when |
|---|---|---|
| `kickcat` | The shared protocol code, the slave stack and the master stack | Always; the KickOS build leaves the master out |
| `kickcat_simulation` | Slaves built from JSON files, device models, topologies | On Linux and Windows, with the `simulation` option and the ESI parser |
| Python module `kickcat` | Bindings of the master | When building the Python package |

The layers inside `kickcat` are drawn in [The big picture](big-picture.md#the-layers).

## Header paths

Every part puts its headers under a `kickcat/` include directory, so you cannot tell which
part a header belongs to from its include path alone:

| Include | Part | Source directory |
|---|---|---|
| `kickcat/Bus.h` | Master | `lib/master/include/` |
| `kickcat/slave/Slave.h`, `kickcat/PDO.h` | Slave | `lib/slave/include/` |
| `kickcat/Frame.h`, `kickcat/Mailbox.h` | Shared | `lib/include/` |
| `kickcat/simulation/SimulatedSlave.h` | Simulation | `lib/simulation/include/` |

## Names that clash

| Name | What it is | Header |
|---|---|---|
| `kickcat::Slave` | The master's record of one remote slave: addresses, EEPROM contents, mailbox, process image offsets | `kickcat/Slave.h` |
| `kickcat::slave::Slave` | The slave stack on a device: state machine, process data and mailbox for one ESC | `kickcat/slave/Slave.h` |
| `kickcat::ENI::Slave` | One slave entry of a parsed ENI file | `kickcat/ENI/Config.h` |
| `kickcat::mailbox::request::Mailbox` | The master's queue of mailbox requests for one slave | `kickcat/Mailbox.h` |
| `kickcat::mailbox::response::Mailbox` | The device's mailbox, with the handlers that answer requests | `kickcat/Mailbox.h` |
| `kickcat::ENI::Mailbox`, `kickcat::ESI::Mailbox` | The mailbox settings read from an ENI or ESI file | `kickcat/ENI/Config.h`, `kickcat/ESI/Device.h` |
| `kickcat::ESM::StateMachine` | The EtherCAT state machine of a slave | `kickcat/ESM.h` |
| `kickcat::CoE::CiA::DS402::StateMachine` | The state machine of a CiA 402 drive | `kickcat/CoE/CiA/DS402/StateMachine.h` |
| `kickcat::Link` | The master's transport | `kickcat/Link.h` |
| `kickcat::sim::Link` | One cable in a simulator topology | `kickcat/simulation/Topology.h` |
| `kickcat::Frame` | An EtherCAT frame, built or read by the master | `kickcat/Frame.h` |
| `kickcat::ENI::Frame` | A frame described in an ENI file | `kickcat/ENI/Config.h` |

In a master application, you read `kickcat::Slave` entries from `bus.slaves()`. In slave
firmware, you create one `kickcat::slave::Slave` and call its `routine()` from your main
loop. Emulator and simulator also have distinct meanings; see the
[glossary](../../reference/glossary.md#kickcat-terms).

## Namespaces

| Namespace | Content |
|---|---|
| `kickcat` | The master stack (`Bus`, `Link`, `Slave`), sockets, frames, the OS layer, and the slave hardware abstractions (`AbstractESC`, `PDO`) |
| `kickcat::slave`, `kickcat::ESM` | The slave stack and its state machine |
| `kickcat::mailbox::request` | Mailbox requests sent by the master |
| `kickcat::mailbox::response` | Mailbox responses sent by a slave |
| `kickcat::CoE`, `kickcat::FoE` | CoE and FoE protocol definitions, the object dictionary, and file storage |
| `kickcat::CoE::CiA::DS402` | The CiA 402 drive profile, with a `Drive` helper on the master |
| `kickcat::ESI`, `kickcat::ENI` | Parsers for ESI and ENI files in XML |
| `kickcat::sim` | The simulation library |

## The repository

| Directory | Content |
|---|---|
| `lib/include/kickcat/` | Public headers of the shared code |
| `lib/src/` | Shared code: frames, SII parser, CoE, FoE, ESI and ENI parsers, OS backends |
| `lib/master/` | Master stack, with its own `include/` |
| `lib/slave/` | Slave stack, ESC drivers and SPI drivers, with their own `include/` |
| `lib/simulation/` | The `kickcat_simulation` library |
| `lib/py_bindings/`, `py_bindings/` | Python bindings of the master |
| `examples/master/` | Master applications, one per device or use case |
| `examples/slave/` | Slave firmware, sorted by ESC, board and OS |
| `simulation/` | The `network_simulator` program and ready-made slave configurations |
| `tools/` | Command-line tools and graphical tools (KickUI, EEPROM editor) |
| `unit/` | Unit tests (GoogleTest) and their mocks |
| `test/integration/` | Integration tests for ESI catalog startup and hardware |
| `scripts/`, `conan/`, `cmake/` | Build wrappers, dependency profiles, CMake helpers |

All installed headers are part of the public API. This includes protected members.

## One example, top to bottom

[Your first bus](../../get-started/first-bus.md) follows the `simulated_bus` example through
both stacks: the ESI parser, emulated slave, loopback transport, and master.

## Where to go next

- The layers and boundaries: [The big picture](big-picture.md).
- The principles behind this layout: [Principles](principles.md).
- The master, from discovery to OP: [The master](master.md).
- The slave stack: [The slave stack](slave.md).
- The list of all chapters: [the guide's index](../index.md).

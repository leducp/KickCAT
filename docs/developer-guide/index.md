# Developer guide

!!! abstract "TL;DR"
    - Start with [The big picture](architecture/big-picture.md), then follow the reading
      path for your task.
    - Each page explains a problem, the available options and why KickCAT chose its
      design. The headers provide the full API.
    - You need to read C++ and to have built a CMake project.
    - New to EtherCAT? Read [EtherCAT in ten minutes](../get-started/ethercat-in-ten-minutes.md)
      first.

## Reading paths

| To... | Read, in order |
|---|---|
| Understand KickCAT as a whole | [The big picture](architecture/big-picture.md) → [Principles](architecture/principles.md) → [A map of the code](architecture/code-map.md) |
| Work on the master | [The master](architecture/master.md) → [Transport](architecture/transport.md) → [Mailboxes in KickCAT](architecture/mailboxes.md) → [Distributed clocks](architecture/distributed-clocks.md) |
| Work on the slave stack or port a board | [The slave stack](architecture/slave.md) → [Mailboxes in KickCAT](architecture/mailboxes.md) → [From XML to bytes](architecture/device-descriptions.md) → [Operating systems and porting](architecture/platform.md) |
| Work on the simulator | [Simulation internals](architecture/emulation.md) → [Transport](architecture/transport.md) |
| Change anything | [Testing a change](contributing/testing.md) → [Guidelines](contributing/index.md) |

## The example board

The pages use the **Freedom K64F board** as a running example. It is an NXP development
board with a LAN9252 ESC. KickCAT includes its firmware and the XML file that describes
the board.

- **3 output bytes** set the red, green and blue levels of an LED.
- **12 input bytes** hold three accelerometer and three magnetometer readings, each a signed
  16-bit integer.
- **A mailbox** lets the master read and write configuration objects over CoE.

No board? [Your first bus](../get-started/first-bus.md) shows how to emulate it in one
process.

## All pages

| Page | What you learn |
|---|---|
| [EtherCAT basics](ethercat/index.md) | One topic per page, in more depth than the introduction: frames, the slave controller, states, process data, mailboxes, clocks and device files. |
| [The big picture](architecture/big-picture.md) | The layers, the swappable boundaries, and how the same code runs on hardware or in simulation. |
| [Principles](architecture/principles.md) | What KickCAT is for, and the principles every page applies. |
| [A map of the code](architecture/code-map.md) | Build targets, directories, namespaces, and names that clash. |
| [The master](architecture/master.md) | Startup through OP, the process image, and the cyclic loop. |
| [Transport](architecture/transport.md) | How a datagram travels from the master and back, and how redundancy works. |
| [Mailboxes in KickCAT](architecture/mailboxes.md) | Requests on the master, responses on the slave, and how to add a protocol. |
| [The slave stack](architecture/slave.md) | The state machine, the ESC abstraction, process data, and how to port to a new board. |
| [Distributed clocks](architecture/distributed-clocks.md) | How the master sets up the clocks and synchronizes its cycle with them. |
| [Simulation internals](architecture/emulation.md) | How the emulator runs the real slave stack with a software ESC and network. |
| [From XML to bytes](architecture/device-descriptions.md) | How XML files produce memory images, object dictionaries, and network configurations. |
| [Operating systems and porting](architecture/platform.md) | The OS layer, the supported platforms, and what a new one must provide. |
| [Testing a change](contributing/testing.md) | Which kind of test fits which kind of change. |

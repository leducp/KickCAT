# EtherCAT basics

!!! abstract "TL;DR"
    - These eight short pages teach the EtherCAT you need to use and change KickCAT. No
      experience with industrial networks is needed.
    - Read them in order. They all follow one board, the Freedom K64F, with an LED and two
      sensors.
    - Each page ends with what KickCAT does with the concept and the matching panel of the ETG
      [poster][etg-poster].

## Reading order

```mermaid
flowchart LR
    subgraph wire["The wire"]
        w["What is EtherCAT?"] --> f["Frames and datagrams"]
    end
    subgraph slave["The slave"]
        e["Inside a slave"] --> s["The state machine"]
    end
    subgraph data["The data"]
        p["Process data"] --> m["Mailboxes"]
    end
    subgraph network["The network"]
        t["Topology and clocks"] --> d["Describing a device"]
    end
    wire --> slave --> data --> network
```

| Page | Answers | In KickCAT | On the poster |
|---|---|---|---|
| [What is EtherCAT?](what-is-ethercat.md) | How does one frame serve every device? | `Bus`, `slave::Slave` | Frame processing and examples |
| [Frames and datagrams](frames-and-datagrams.md) | How does a slave find its data, and how does the master check the result? | `Link`, `Frame` | Frame processing and examples |
| [Inside a slave: the ESC](inside-a-slave.md) | How does a slave share data with its application? | `AbstractESC`, `Lan9252`, `EmulatedESC` | SubDevice structure and ESC, SM and FMMU |
| [The EtherCAT state machine](state-machine.md) | How does a slave start, change state and report errors? | `Bus::requestState()`, `ESM::StateMachine` | ESM |
| [Process data](process-data.md) | How are inputs and outputs exchanged every cycle? | `Bus::createMapping()`, `PDO` | Process data, Terminology |
| [Mailboxes: CoE and FoE](mailboxes.md) | How do messages travel outside the cycle? | `Bus::readSDO()`, `MailboxSequencer` | CoE |
| [Topology, redundancy and clocks](topology-and-clocks.md) | How does a frame route, survive a broken cable, and keep time? | `Link`, `Bus::enableDC()` | DC unit and synchronization |
| [Describing a device](device-descriptions.md) | How does a master identify and configure a slave? | `ESI::Parser`, `eeprom::SII` | SubDevice structure and ESC |

## With the poster

The poster puts the whole protocol on one sheet, which can be hard to read as a first
introduction. Read a page here first, then its panel as a reminder. For full details, see
the [specifications](../../reference/glossary.md#where-to-look-it-up).

## Already know EtherCAT?

Skip to [Overview and principles](../architecture/principles.md), or write a first program
with [Your first bus](../../get-started/first-bus.md).

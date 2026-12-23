# EtherCAT basics

!!! abstract "TL;DR"
    - New to EtherCAT? Read [EtherCAT in ten minutes](../../get-started/ethercat-in-ten-minutes.md)
      first.
    - These eight pages take one topic each and go deeper. Read them in order, or pick the one
      you need.
    - Each page ends with what KickCAT does with the concept. Most examples use one board, the
      Freedom K64F, with an LED and two sensors.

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

| Page | Answers | In KickCAT |
|---|---|---|
| [What is EtherCAT?](what-is-ethercat.md) | How does one frame serve every device? | `Bus`, `slave::Slave` |
| [Frames and datagrams](frames-and-datagrams.md) | How does a slave find its data, and how does the master check the result? | `Link`, `Frame` |
| [Inside a slave: the ESC](inside-a-slave.md) | How does a slave share data with its application? | `AbstractESC`, `Lan9252`, `EmulatedESC` |
| [The EtherCAT state machine](state-machine.md) | How does a slave start, change state and report errors? | `Bus::requestState()`, `ESM::StateMachine` |
| [Process data](process-data.md) | How are inputs and outputs exchanged every cycle? | `Bus::createMapping()`, `PDO` |
| [Mailboxes: CoE and FoE](mailboxes.md) | How do messages travel outside the cycle? | `Bus::readSDO()`, `MailboxSequencer` |
| [Topology, redundancy and clocks](topology-and-clocks.md) | How does a frame route, survive a broken cable, and keep time? | `Link`, `Bus::enableDC()` |
| [Describing a device](device-descriptions.md) | How does a master identify and configure a slave? | `ESI::Parser`, `eeprom::SII` |

## With the poster

Read a page here first, then its [poster][etg-poster] panel as a reminder. The glossary lists
the [panel and the specifications](../../reference/glossary.md#where-to-look-it-up) for each
topic.

## Already know EtherCAT?

Skip to [The big picture](../architecture/big-picture.md), or write a first program
with [Your first bus](../../get-started/first-bus.md).

# Tutorials

!!! abstract "TL;DR"
    - Four short programs take a master from discovering the slaves to running a cyclic loop
      with mailbox requests. Each page builds on the previous one.
    - They run against `network_simulator`, which emulates a Freedom K64F board. Pass a
      network card instead to run them on real hardware.
    - The code on each page comes from `examples/master/tutorial/`, which CI compiles.
    - New to EtherCAT? Read [EtherCAT in ten minutes](../get-started/ethercat-in-ten-minutes.md)
      first. Each page then links to the [EtherCAT basics](../developer-guide/ethercat/index.md)
      page it relies on.

## What you build

```mermaid
flowchart LR
    d["Discover the bus<br/>init()"] --> o["Reach OP<br/>createMapping()"]
    o --> c["Run a cyclic loop<br/>Timer"]
    c --> m["Use the mailbox<br/>readSDO()"]
```

| Page | You learn to | Program |
|---|---|---|
| [Discover the bus](master/discover.md) | connect to a bus and list its slaves | `tutorial_discover` |
| [Reach OP](master/operational.md) | map the process data and bring every slave to OP | `tutorial_operational` |
| [Run a cyclic loop](master/cyclic-loop.md) | exchange process data at a fixed period | `tutorial_cyclic` |
| [Use the mailbox](master/mailbox.md) | read and write CoE objects, before and during the loop | `tutorial_mailbox` |

## Set up

1. [Build KickCAT from source](../get-started/installation.md#build-from-source). The
   tutorial programs build with the master examples, into `build/examples/master/tutorial/`.
2. In a first terminal, start the simulator with one Freedom K64F board:

    ```bash
    ./build/simulation/network_simulator -i tap:server \
        -s simulation/slave_configs/freedom-k64f.json
    ```

3. In a second terminal, run each program with `-i tap:client`. Keep the simulator running
   between programs.

```mermaid
flowchart LR
    subgraph t2["Terminal 2: your program"]
        prog["Bus, Link"] --> tc["TapSocket<br/>tap:client"]
    end
    subgraph t1["Terminal 1: network_simulator"]
        ts["TapSocket<br/>tap:server"] --> slave["EmulatedESC<br/>slave::Slave"]
    end
    tc <-->|shared memory| ts
```

The simulator runs the real slave stack with the board's EEPROM image and object dictionary.
It sets every input byte to the same value, then raises that value every 1000 frames so you
can watch the inputs change.

## On real hardware

Pass the network card that the board is connected to, or `"?"` to choose from a list:

```bash
sudo ./build/examples/master/tutorial/tutorial_discover -i eth0
```

Raw sockets need root, or the `cap_net_raw` and `cap_net_admin` capabilities. To set up a
Freedom K64F board, see [Hardware](../user-guide/hardware.md).

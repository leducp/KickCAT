# Discover the bus

!!! info "EtherCAT refresher"
    Basics: [Frames and datagrams](../../developer-guide/ethercat/frames-and-datagrams.md). [Poster][etg-poster] →
    *Frame processing and examples*: the *Commands* and *Working Counter* tables. Details:
    [ETG.1000][etg1000].4.

!!! abstract "TL;DR"
    You open a socket, wrap it in a `Link` and a `Bus`, and call `init()`. The bus finds the
    slaves, gives each one an address, reads its EEPROM, and leaves it in PRE-OP.

## Before you start

Start the simulator as shown in [Set up](../index.md#set-up).

## 1. Connect to the bus

```cpp
--8<-- "examples/master/tutorial/discover.cc:connect"
```

- `createSockets()` turns the `-i` argument into a socket: a `TapSocket` for `tap:client`, a
  raw socket for a network card. The second argument names the redundancy interface; leave it
  empty to get a `SocketNull`, which means no redundancy.
- `Link` packs datagrams into frames and sends them through the sockets. It calls the last
  argument when cable redundancy activates.
- `Bus` is the master. Every call in these tutorials goes through it.

## 2. Initialize the bus

```cpp
--8<-- "examples/master/tutorial/discover.cc:init"
```

```mermaid
flowchart LR
    count["Count the slaves<br/>BRD"] --> addr["Assign addresses<br/>APWR"]
    addr --> init["INIT"] --> eeprom["Read each EEPROM"]
    eeprom --> mbx["Configure mailboxes"] --> preop["PRE-OP"]
```

The argument to `init()` sets the PDI and process data watchdogs. `init()` throws if no slave
answers or if a slave refuses a state.

## 3. Print what each slave reports

```cpp
--8<-- "examples/master/tutorial/discover.cc:print"
```

- `bus.slaves()` holds one `Slave` record for each slave, in wiring order.
- `address` is the station address assigned by `init()`, starting at 1001.
- `sii` holds the EEPROM content: identity, mailbox sizes, SyncManagers and PDOs.
- `getCurrentState()` reads the slave's AL status.

## Run it

```bash
./build/examples/master/tutorial/tutorial_discover -i tap:client
```

```text
Opening nominal interface:   tap_nominal
Opening redundant interface: None
Found 1 slave(s)
1001  pre-op    vendor 0x0000079a  product 0x00defede  KickCAT slave stack example
```

!!! tip "Try it"
    Restart the simulator with a second slave, then run the program again:

    ```bash
    ./build/simulation/network_simulator -i tap:server \
        -s simulation/slave_configs/freedom-k64f.json simulation/slave_configs/xmc4800.json
    ```

    For the full EEPROM and ESC description of each slave, call `printInfo(slave)` and
    `printESC(slave)` from `kickcat/Prints.h`.

!!! warning "`No slave detected`"
    No simulator is running, or two simulators share the same TAP name. Start exactly one
    simulator, then run the program again.

## Recap

| You did | With |
|---|---|
| Opened the bus | `createSockets()`, `Link`, `Bus` |
| Found the slaves and brought them to PRE-OP | `Bus::init()` |
| Read their identity and state | `bus.slaves()`, `Slave::sii`, `Bus::getCurrentState()` |

Next: [Reach OP](operational.md).

# ENI support

KickCAT can load an EtherCAT Network Information (ENI) XML file and execute its
startup commands to configure a master bus. This support is **experimental** and
has been tested only with the in-process simulator.

Enable `eni_parser` to load XML files. The `eni_sequencer` example also needs
`esi_parser` and `master_examples` (all enabled by default). See
[Building](building.md) for prerequisites:

```bash
source .venv/bin/activate
./scripts/configure.sh build --with=eni_parser --with=esi_parser --with=master_examples
./scripts/setup_build.sh build
cd build && make -j
cd ..
./build/examples/master/eni_sequencer/eni_sequencer \
    -n unit/kickcat_eni_test_drives.xml \
    -e simulation/slave_configs/ecat402-drive.xml
```

`eni_sequencer` creates a simulated bus from the ESI file. To inspect an ENI
without starting a bus, run `./build/examples/master/load_eni/load_eni -f FILE`.

## Using the sequencer

`ENI::loadFile()` returns a configuration for `ENI::Sequencer::create()`. Both
return a `result`: on refusal, its error code says why (`xml::Error` for the file,
`ENI::Error` for the sequencer). Build with `DEBUG_ENI_ERROR` to log the element or
the slave at fault.
Keep the configuration and the link alive for as long as the sequencer uses them.
The sequencer runs the ENI startup commands; do not also call `Bus::init()` or
`Bus::createMapping()`.

```cpp
result<ENI::Config> config = ENI::loadFile(path);
result<ENI::Sequencer> created = ENI::Sequencer::create(bus, link, *config);
ENI::Sequencer& sequencer = *created;
sequencer.requestState(State::SAFE_OP);

std::vector<uint8_t> iomap(sequencer.processImageSize());
sequencer.mapProcessImage(iomap.data(), iomap.size());
bus.processDataReadWrite(error);

sequencer.requestState(State::OPERATIONAL, [&]()
{
    bus.processDataReadWrite(error);
});
```

The process image becomes available at SAFE_OP. Outputs must be exchanged
before requesting OP; the callback keeps them cycling while the transition is
checked. See [`eni_sequencer.cc`](https://github.com/leducp/KickCAT/blob/master/examples/master/eni_sequencer/eni_sequencer.cc)
for a complete example. `cycleTime()` and `shiftTime()` expose the common DC
timing, when the ENI specifies it, for `Bus::enableDC()`.

## Current limits

- The detected slave count, vendor IDs and product codes must match the ENI
  and the devices' SII data; revisions are not compared. Mailbox and process
  data layouts are checked against the registers programmed by the ENI.
- Process data must be mapped on whole bytes, with one FMMU per direction:
  terminals smaller than a byte (e.g. EL1014) and read/write FMMUs are refused.
- The process image must be mapped again after each transition to SAFE_OP.
- Cable redundancy is not supported while the startup commands run.
- Every DC slave must share the same cycle and shift time.
- CoE uploads read into a buffer the size of their `Data`; the value read is
  not checked. SoE, EoE, FoE, AoE and VoE startup commands are not executed.
  Bootstrap, HotConnect and `PreviousPort` checks are not supported.
- The regular `Bus` exchange builds its own frames from the process data
  mapping read back from the slaves: ENI `<Cyclic>` frames only serve to check
  that mapping, and their `CycleTime` is the application's to use.
  `<ProcessImage>` variables are parsed but not used.
- Mailboxes are polled slave by slave: `MailboxStates` and the status FMMUs it
  describes are not used.
- Each startup command uses its own round trip; `Requires=frame/cycle` is not
  implemented. A failed command throws, without automatic recovery. Slaves that
  disagree with the ENI throw a `std::system_error` with an `ENI::Error` code.
- `Validate` only supports the default `EQ` comparison: `NONE` skips the check
  and the other comparison types are refused when loading the file.

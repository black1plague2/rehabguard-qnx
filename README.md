# RehabGuard

**A real time safety guard for hand rehabilitation robots, built for QNX 8.0.**

After a stroke, many people lose the use of their hand. Robotic finger exoskeletons can give them hundreds of guided repetitions a day, far more than a therapist can do by hand. The risk is that a motor strong enough to move a stiff finger is also strong enough to hurt it, especially when the patient has a sudden spasm.

RehabGuard sits between the exercise software and the motor. It checks every single motor command (designed for 1,000 a second; the emulator in our video runs slower) against limits the therapist set for that patient. The motor starts switched off and only moves after the therapist starts the session. If something goes wrong (a spasm, a crash, a broken sensor, a bad AI suggestion) the motor goes limp in a fraction of a second and stays off until the therapist says it is safe. After a spasm the patient gets a rest, and the exercise range shrinks a little.

An AI assistant (Gemini) helps the therapist: it writes a plain English session report, suggests how to adjust the next exercise, and turns a quick note ("she's tired today, go easier") into new safety limits. But it can only *suggest*. Every plan it proposes must fit inside the therapist's limits, and it can only ever make those limits stricter, never looser. The QNX safety supervisor decides.

> Category: **Robotics & Medical**. Built for QNX 8.0 (x86_64, in QEMU). Status, 11 Dec: built with `qcc` for QNX 8.0 and run on the QEMU target; the raw output is in [docs/evidence](docs/evidence/) (131 C checks pass on QNX, rogue program refused, killed processes restart with the motor off).

## How it works

```mermaid
flowchart LR
    subgraph QNX["QNX 8.0 target"]
        P["rg-plant<br/>resource manager<br/>/dev/rehab/joint0<br/>(motor + sensor)"]
        S["rg-supervisor<br/>safety rules<br/>(only writer of torque)"]
        C["rg-controller<br/>1 kHz by design (slower on the emulator)<br/>exercise loop"]
        T["rg-telemetry<br/>low priority"]
        C -- "MsgSend: torque request<br/>(priority inheritance)" --> S
        S -- "devctl: allowed torque" --> P
        T -- "MsgSend: status / plan / limits / start" --> S
        L["qnx/start.sh<br/>restarts crashed processes"] -.-> C
    end
    subgraph Host["Therapist's PC (not real time)"]
        D["Dashboard"]
        G["Gemini<br/>reports + plan ideas"]
        D <--> G
    end
    T <-- "TCP JSON" --> D
```

1. **rg-plant** pretends to be the hardware: a finger joint with a motor, an encoder and a simulated stroke patient (stiffness, spastic tone, voluntary effort). It appears as a QNX device, `/dev/rehab/joint0`, so a real motor driver can replace it later without changing anything else.
2. **rg-controller** runs the exercise: a smooth bend and straighten movement, with assistance that the therapist can turn down as the patient improves.
3. **rg-supervisor** receives every motor command over QNX message passing and applies the safety rules before anything reaches the motor. It is the only process allowed to write torque, and it asks the QNX kernel who sent each message: only the controller may ask for force, only telemetry may send commands.
4. **rg-telemetry** streams data to the dashboard at low priority, so a slow network can never delay the control loop.

## The safety rules

| What happens | What RehabGuard does |
|---|---|
| Command asks for too much force | cuts it down to the patient's limit |
| Finger gets near the edge of its safe range | blocks any push further out |
| Device is switched on | motor stays off until the therapist starts the session |
| Finger goes past its range, moves too fast, or the patient spasms for 20 ms | motor off, latched until the therapist restarts |
| Patient spasms | 10 s rest before a restart is allowed, and the range shrinks a little |
| 3 spasms, or 20 minutes after the session first starts | session over |
| Force changes too suddenly | ramped smoothly |
| Exercise software crashes or freezes | motor off within one watchdog period (5 ms by design, 20 ms on the emulator); if it crashed, the start script restarts it |
| Encoder stops working or its data gets old | motor off |
| AI suggests an exercise outside the limits, or tries to loosen a limit | rejected (at run time limits can only get stricter) |
| Another program on the robot tries to drive the motor (`tools/rg_rogue.c`) | refused twice: QNX will not let it open the drive for writing, and the supervisor refuses its user id |
| Therapist presses restart while the hand is still moving or spasming | restart refused |

Full hazard table with code and test links: [docs/HAZARDS.md](docs/HAZARDS.md).

## Where QNX is used (for reviewers)

| QNX feature | File |
|---|---|
| Resource manager (`resmgr_attach`, `io_read`, `io_devctl`) | [src/plant/rg_plant.c](src/plant/rg_plant.c) |
| Native message passing (`name_attach`, `MsgReceive`, `MsgReply`, `MsgSend`), pulses | [src/supervisor/rg_supervisor.c](src/supervisor/rg_supervisor.c), [src/controller/rg_controller.c](src/controller/rg_controller.c) |
| Sender identity from the kernel (`ConnectClientInfo`), message length checks (`_msg_info`) | supervisor |
| Bounded calls (`TimerTimeout` on `devctl` and `MsgSend`) so nothing can hang the safety loop | supervisor, controller |
| System logger (`slog2`) | supervisor |
| Timer pulses, 1 kHz by design and slower on the emulator (`timer_create` + `SIGEV_PULSE_INIT`), `SCHED_FIFO` priorities | supervisor, controller |
| Process restart: the plain launcher (`qnx/start.sh`) restarts crashed processes. SLM (System Launch and Monitor) is planned, not yet checked on the target | [qnx/start.sh](qnx/start.sh), [qnx/slm/rehabguard-slm.xml](qnx/slm/rehabguard-slm.xml) |
| Least privilege: the supervisor, controller and telemetry each drop to their own user after start up; only the supervisor's user can write the drive (the simulated drive itself stays root, as a real driver would) | [src/common/rg_priv.h](src/common/rg_priv.h), [qnx/start.sh](qnx/start.sh) |
| The therapist's prescription (range, force, speed, rest, session length) is a file owned by root, read once at start up; a typo or an unsafe value refuses the whole file | [qnx/rx/patient_01.rx](qnx/rx/patient_01.rx), [src/common/rx.c](src/common/rx.c) |
| One script captures the proof from the target (processes, users, refusals, restarts, system log) | [qnx/evidence.sh](qnx/evidence.sh) |
| Build with `qcc` for QNX 8.0 x86_64 | [Makefile](Makefile) |

## Try it

Build and run on QNX 8.0: [docs/SETUP.md](docs/SETUP.md).

No QNX yet? The same safety code runs in a host simulation (clearly labelled, no real time behaviour):

```sh
make sim                            # builds build/host/hostsim (hostsim.exe on Windows)
python3 host/bridge.py --sim        # open http://localhost:8080
```

Tests: `make test-host` runs 131 C checks across three test programs (the command prints the total) and 13 Python tests, including a 20 second closed loop exercise with zero false stops, a spasm that is stopped within 60 ms of onset, and the rest, range and session rules.

## What this is not

A research prototype, not a medical device. It is not certified and has not been used on people. The patient is simulated. Timing numbers we show are for our own software on an emulated target, not measurements of QNX.

## Licence

MIT, see [LICENSE](LICENSE).

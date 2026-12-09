# RehabGuard

**A real-time safety guard for hand-rehabilitation robots, built on QNX 8.0.**

After a stroke, many people lose the use of their hand. Robotic finger exoskeletons can give them hundreds of guided repetitions a day, far more than a therapist can do by hand. The risk is that a motor strong enough to move a stiff finger is also strong enough to hurt it, especially when the patient has a sudden spasm.

RehabGuard sits between the exercise software and the motor. It checks every single motor command, 1,000 times a second, against limits the therapist set for that patient. If something goes wrong (a spasm, a crash, a broken sensor, a bad AI suggestion) the motor goes limp within milliseconds and stays off until the therapist says it is safe.

An AI assistant (Gemini) helps the therapist: it writes a plain-English session report and suggests how to adjust the next exercise. But it can only *suggest*. The QNX safety supervisor decides.

> Category: **Robotics & Medical**. Runs on QNX 8.0 (x86_64 in QEMU; Raspberry Pi 5 build supported).

## How it works

```mermaid
flowchart LR
    subgraph QNX["QNX 8.0 target"]
        P["rg-plant<br/>resource manager<br/>/dev/rehab/joint0<br/>(motor + sensor)"]
        S["rg-supervisor<br/>safety rules<br/>(only writer of torque)"]
        C["rg-controller<br/>1 kHz exercise loop"]
        T["rg-telemetry<br/>low priority"]
        C -- "MsgSend: torque request<br/>(priority inheritance)" --> S
        S -- "devctl: allowed torque" --> P
        T -- "MsgSend: status / plan / reset" --> S
        SLM["SLM<br/>restarts crashed processes"] -.-> C
    end
    subgraph Host["Therapist's PC (not real-time)"]
        D["Dashboard"]
        G["Gemini<br/>reports + plan ideas"]
        D <--> G
    end
    T <-- "TCP JSON" --> D
```

1. **rg-plant** pretends to be the hardware: a finger joint with a motor, an encoder and a simulated stroke patient (stiffness, spastic tone, voluntary effort). It appears as a QNX device, `/dev/rehab/joint0`, so a real motor driver can replace it later without changing anything else.
2. **rg-controller** runs the exercise: a smooth bend-and-straighten movement, with assistance that the therapist can turn down as the patient improves.
3. **rg-supervisor** receives every motor command over QNX message passing and applies the safety rules before anything reaches the motor. It is the only process allowed to write torque.
4. **rg-telemetry** streams data to the dashboard at low priority, so a slow network can never delay the control loop.

## The safety rules

| What happens | What RehabGuard does |
|---|---|
| Command asks for too much force | cuts it down to the patient's limit |
| Finger gets near the edge of its safe range | blocks any push further out |
| Finger goes past its range, moves too fast, or the patient spasms for 20 ms | motor off, latched until the therapist resets |
| Exercise software crashes or freezes | motor off within 5 ms, QNX restarts the software |
| Encoder stops working | motor off |
| AI suggests an exercise outside the therapist's limits | rejected |
| Therapist presses reset while the hand is still moving or spasming | reset refused |

Full hazard table with code and test links: [docs/HAZARDS.md](docs/HAZARDS.md).

## Where QNX is used (for reviewers)

| QNX feature | File |
|---|---|
| Resource manager (`resmgr_attach`, `io_read`, `io_devctl`) | [src/plant/rg_plant.c](src/plant/rg_plant.c) |
| Native message passing (`name_attach`, `MsgReceive`, `MsgReply`, `MsgSend`), pulses | [src/supervisor/rg_supervisor.c](src/supervisor/rg_supervisor.c), [src/controller/rg_controller.c](src/controller/rg_controller.c) |
| Timer pulses at 1 kHz (`timer_create` + `SIGEV_PULSE_INIT`), `SCHED_FIFO` priorities | supervisor, controller |
| SLM (System Launch and Monitor) restart | [qnx/slm/rehabguard-slm.xml](qnx/slm/rehabguard-slm.xml) |
| Security policy: only the supervisor may drive the motor | [qnx/secpol/rehabguard.secpol](qnx/secpol/rehabguard.secpol) |
| Build with `qcc` for x86_64 / aarch64le | [Makefile](Makefile) |

## Try it

Build and run on QNX 8.0: [docs/SETUP.md](docs/SETUP.md).

No QNX yet? The same safety code runs in a host simulation (clearly labelled, no real-time behaviour):

```sh
gcc -std=c99 -O2 -o build/host/hostsim tools/hostsim.c src/common/safety.c src/common/model.c -lm
python3 host/bridge.py --sim        # open http://localhost:8080
```

Tests: `make test-host` runs 27 checks, including a 20-second closed-loop exercise with zero false stops and a spasm that is stopped within 60 ms of onset.

## What this is not

A research prototype, not a medical device. It is not certified and has not been used on people. The patient is simulated. Timing numbers we show are for our own software on an emulated target, not measurements of QNX.

## Licence

MIT, see [LICENSE](LICENSE).

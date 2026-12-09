# Hazard analysis and traceability

A short hazard analysis in the style of ISO 14971 (risk management), with each control traced to code and to a test, the way IEC 62304 asks for traceability. RehabGuard is a research prototype. It is **not** a certified medical device and makes no claim of compliance. The point is to show the architecture a real device would build on.

Device: a powered finger exoskeleton that moves a stroke patient's index finger (MCP joint) through a prescribed flexion and extension exercise.

| # | Hazard | Cause | Harm | Control in RehabGuard | Where (code) | Verified by |
|---|---|---|---|---|---|---|
| H1 | Joint forced past its safe range | controller bug, bad plan, sensor offset | ligament or joint injury | Soft zone blocks outward torque near the edge; outside the range → latched stop | `safety.c` `rg_safety_check` (ROM edge, ROM exceeded) | `test_safety.c`: "push into ROM edge removed", "ROM exceeded latches E-stop" |
| H2 | Excessive torque | controller gain error, overflow | pain, tissue damage | Torque cap per patient, absolute device cap that no setting can exceed | `safety.c` torque cap, `rg_limits_valid` | "over-torque clamped", "torque above device cap rejected" |
| H3 | Robot fights a spasm | involuntary muscle contraction while the motor drives | tendon or muscle injury | Counter-torque above the limit for 20 ms → motor goes limp (latched) | `safety.c` spasm rule | "20 ms counter-torque is a spasm", closed-loop "spasm rule stops torque within 60 ms of onset" |
| H4 | Fast, jerky movement | instability, sudden plan change | injury, fear, loss of trust | Overspeed stop; plans change only at a cycle boundary; bumpless restart after a stop | `safety.c` overspeed; `rg_controller.c` plan switch; `model.c` `rg_ctrl_restart` | "overspeed latches"; hostsim scenario in README |
| H5 | Controller crashes or hangs | software fault | motor keeps last torque | Supervisor watchdog: no command for 5 ms → stop. Drive-level 20 ms timeout in the plant as a second, independent layer. SLM restarts the controller | `rg_supervisor.c` `on_tick`; `rg_plant.c` `DRIVE_TIMEOUT_NS`; `qnx/slm` | "watchdog fires after 5 ms silence"; video: kill controller |
| H6 | Encoder fault | broken cable, frozen value | robot drives blind | Sensor plausibility flag → latched stop | `safety.c` sensor fault; `rg_plant.c` | "sensor fault latches"; video: encoder freeze |
| H7 | Corrupt command | memory error, NaN | undefined motion | Non-finite request → latched stop | `safety.c` bad request | "NaN request latches" |
| H8 | Unsafe AI suggestion | model hallucination, prompt injection | any of H1-H4 | AI only proposes; the supervisor validates every plan against clinician limits; AI is on the host, outside the real-time path | `safety.c` `rg_plan_valid`; `rg_supervisor.c` SET_PLAN | "plan into ROM margin rejected", "assist gain > 1 rejected"; video: red-team plan rejected |
| H9 | Unauthorised process drives the motor | compromised telemetry or network service | any | Only the supervisor may open the actuator for writing (security policy); plant refuses torque from read-only openers | `qnx/secpol/rehabguard.secpol`; `rg_plant.c` `_IO_FLAG_WR` check | manual test on target (see SETUP) |
| H10 | Restart into an unsafe state | resume while spasm continues or hand still moving | repeat of H3/H4 | Reset refused unless the hand is calm and inside range; latched stops need a human | `safety.c` `rg_safety_reset` | "reset refused while outside ROM"; dashboard refusal message |
| H11 | Network or AI slowness delays control | shared CPU | missed control deadlines | Priorities: plant 63 > supervisor 60 > controller 50 > telemetry 10; synchronous message passing with priority inheritance; AI and dashboard live on another machine | `qnx/start.sh`, `qnx/slm` | measured on target: controller worst lateness (our own code) |

## Why QNX for this

- **Message passing with priority inheritance.** The controller's `MsgSend` hands its priority to the supervisor for that request, so the safety check runs at control priority, with no queue and no shared memory to lock.
- **Microkernel isolation.** The plant driver, the supervisor, the controller and the network bridge are separate processes with separate address spaces. A crash in one cannot corrupt another.
- **SLM and a latched safe state.** QNX restarts a failed controller; the supervisor keeps the motor off until a therapist confirms.
- **Security policies.** Only one process can ever write torque.
- **A product path.** QNX offers QNX OS for Safety with IEC 62304 Class C pre-certification, and medical robots such as Kinova's KIMA arm are built on QNX OS 8.0, so the same architecture can move toward a real device.

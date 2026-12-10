# everest-timer

Header-only callback timer for EVerest libraries and modules: `Everest::Timer<Clock>` in
`include/everest/timer.hpp`, a thin wrapper around a `boost::asio` waitable timer. It is built
as part of the EVerest tree; link `everest::timer` in CMake or depend on
`//lib/everest/timer:libtimer` in Bazel.

## Usage

```cpp
#include <everest/timer.hpp>

Everest::SteadyTimer heartbeat;
heartbeat.interval([] { send_heartbeat(); }, std::chrono::seconds(60));

Everest::SteadyTimer retry;
retry.timeout([] { reconnect(); }, std::chrono::seconds(5));

Everest::SystemTimer reservation_expiry;
reservation_expiry.at([] { expire_reservation(); }, expiry_time_point);

heartbeat.stop();
```

| Member | Effect |
|---|---|
| `timeout(callback, duration)` | run `callback` once after `duration` |
| `interval(callback, duration)` | run `callback` every `duration`, the first time after `duration`; a zero duration does nothing |
| `at(callback, time_point)` | run `callback` once at `time_point` |
| `stop()` | cancel the pending wait |
| `is_running()` | whether a wait is armed |

Each of `timeout`, `interval` and `at` also has an overload without the callback, which reuses
the callback given before or to the constructor. Arming a timer cancels its previous wait.

`SteadyTimer` and `SystemTimer` are both `Timer<date::utc_clock>`, so both follow the system
clock: setting the system time moves their deadlines.

## Threads and lifetime

| Constructor | Where callbacks run |
|---|---|
| `Timer()`, `Timer(callback)` | a thread owned by the timer, started in the constructor and joined in the destructor |
| `Timer(io_context*)`, `Timer(io_context*, callback)` | the thread that runs the given `boost::asio::io_context` |

A timer built on an external `io_context` holds a work guard on it for its whole lifetime, so
`io_context::run()` does not return while the timer exists.

Limitations of the current implementation:

- `stop()` and re-arming cancel a pending wait, but a callback whose wait already completed can
  still run afterwards.
- With an external `io_context`, the destructor does not wait for a running callback, and a
  cancelled `timeout` or `interval` wait still touches the timer when its handler runs. Destroying
  such a timer, also from inside its own callback, is a use-after-free.

## Tests

```bash
cd build && ctest -R everest-timer
```

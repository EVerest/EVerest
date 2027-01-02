# everest-timer

Callback timers for EVerest libraries and modules. It is built as part of the
EVerest tree; link `everest::timer` in CMake or depend on `//lib/everest/timer:libtimer` in
Bazel.

## Usage

```cpp
#include <everest/timer/timer.hpp>

using everest::lib::timer::Timer;
using everest::lib::timer::TimerThread;

class Poller {
public:
    Poller() {
        m_status.interval([this] { send_status(); }, std::chrono::seconds(60));
        m_retry.timeout([this] { reconnect(); }, std::chrono::seconds(5));
        m_expiry.at([this] { expire(); }, expiry_time_point);
    }

private:
    // used by the callbacks, so declared before the timers
    Connection m_connection;

    TimerThread m_timer_thread;
    Timer m_status{&m_timer_thread};
    Timer m_retry{&m_timer_thread};
    Timer m_expiry{&m_timer_thread};
};
```

A `Timer` without a `TimerThread`, or with a null one, starts a thread of its own. Give a timer its own thread only
when its callback may block for long, and let timers of one class share it.

| Member | Effect |
|---|---|
| `timeout(callback, delay)` | run `callback` once after `delay` |
| `interval(callback, period)` | run `callback` every `period`, the first time after `period`; a zero or negative period stops the timer |
| `at(callback, time)` | run `callback` once when the system time reaches `time`, also when that is set in the meantime; at once when `time` is in the past |
| `stop()` | cancel the wait; a callback that is already running may arm the timer again |
| `stop_and_wait()` | cancel the wait and wait for a running callback |
| `is_running()` | whether a wait is armed; a single run counts as disarmed once its callback has started |

Without the callback, `timeout`, `interval` and `at` reuse the one given before or to the
constructor. A timer without a callback stays stopped. Arming a timer cancels its previous wait.

- Declare a timer after everything its callback uses, including other timers. It is then destroyed first, and its
  destructor waits for a running callback. If the callbacks of two timers use each other's timer, no order is safe:
  keep the `TimerThread` in a `std::unique_ptr` and reset that first in the destructor of the class.
- `stop_and_wait()` and the destructor deadlock when the caller holds a lock the callback takes.
- `stop()` and arming do not take back a callback that has already started and waits for the lock the caller
  holds. When such a late run must have no effect, keep the deadline or a counter next to the timer under that
  lock, and compare it in the callback.
- To end a timer whose callback arms it again, use `stop_and_wait()`. After `stop()`, a callback that was
  already running can still arm the timer.
- `at()` takes a `std::chrono::system_clock` time point. `date::utc_clock::to_sys()` converts what
  `ocpp::DateTime::to_time_point()` returns.
- Durations are nanoseconds, which end at 292 years: `std::chrono::hours::max()` overflows before
  the timer sees it.

## Guarantees

- Arming and stopping never wait for a running callback. They may be called from the callback
  and while holding a lock the callback takes.
- Once `stop()` or a re-arm returns, no callback of the earlier wait starts any more.
- After `stop_and_wait()` or the destructor, no callback runs, and the timer is stopped even if the
  callback tried to arm it. When the callback itself calls them, they do not wait.
- While `stop_and_wait()` waits for a callback, arming the timer does not start a wait, no matter which
  thread does it. Arm it after `stop_and_wait()` has returned.
- A callback may re-arm, stop or destroy its own timer, and destroy the `TimerThread`.
- The callbacks of one thread run one after the other, the most overdue one first.
- No timer fires early. Delays and periods are limited to 100 years.
- While the device is suspended, delays and periods stand still. An `at()` whose time passes meanwhile runs when the
  device wakes up.
- An interval keeps its period without drift. When a run starts late by a period or more, the missed
  runs are skipped and the next one is one period after the start of the late run.
- What a callback captured is released without a lock of the timer held: when another callback
  replaces it, or when the timer is destroyed.
- The thread sleeps until the earliest deadline. It does not wake up in between.
- An exception from a callback terminates the process.

A timer may outlive its `TimerThread`, but does not run any more.

## Tests

```bash
cd build && ctest -R everest-timer
```

The tests in `everest-timer_unit_tests` contain the library built on `tests/fake_kernel.hpp`, which replaces
the clocks and `timerfd`s of the kernel, so that a test moves the time and sets the system time.
`everest-timer.asan.*` runs the same tests with AddressSanitizer and UndefinedBehaviorSanitizer, if the
compiler supports them, and `everest-timer.tsan.*` with ThreadSanitizer, when configured with
`-DEVEREST_TIMER_TSAN_TESTS=ON`.

The stress tests run random operations against a model of the timers and random interleavings of
threads. Each repeats for 200 ms. After a change to the library, run them for
longer:

```bash
EVEREST_TIMER_STRESS_MS=10000 ctest -R "everest-timer.*[Ss]tress" -j 8 --output-on-failure
```

A failure prints its seed, and `EVEREST_TIMER_STRESS_SEED=<seed>` runs the test with it again. That
reproduces `TimerModelTest` exactly; for the others it only repeats the random choices.
A deadlock aborts the test, so its core dump shows where the threads wait.

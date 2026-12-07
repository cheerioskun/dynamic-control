# Dynamic-control and XRay on Apple M5 under ARM64 Linux

With one caller continuously executing the target, a warm one-function dynamic-control toggle took **167 ns to enable and 125 ns to disable** at the median. Stock XRay took **2,208 ns and 2,417 ns**, respectively. A caller can begin executing the new path while the controller is still inside its API. Timing those two threads answers different questions.

These results come from a second complete campaign after an initial nine-block run. Both used an Apple M5, Docker's native AArch64 Linux guest, Ubuntu Clang 18.1.3, and dynamic-control source revision `1caf5686`. The controller ran on guest CPU 0 and the callers on guest CPUs 1 through 3. macOS controls physical placement and frequency. Source, compiler options and sampling code are in the [benchmark harness](../../../bench/matrix/README.md).

## Controller cost, caller cost and visibility

![Controller toggle time and extra latency on the first resumed call](toggle.png)

| Median controller wall time | No caller | One caller | Three callers |
|---|---:|---:|---:|
| DC enable | 42 ns | 167 ns | 208 ns |
| DC disable | 42 ns | 125 ns | 167 ns |
| XRay enable | 1.58 µs | 2.21 µs | 2.31 µs |
| XRay disable | 1.54 µs | 2.42 µs | 2.35 µs |

Each transition starts in the opposite state, with the function already resolved and the hook configuration already registered. There are 144 isolated measurements per direction with callers and 540 without. At one caller, enable/disable p95 was 328/209 ns for DC and 4.72/4.70 µs for XRay. The first enable in a fresh process took a median 0.71 µs for DC and 9.71 µs for XRay in the no-caller series, after function lookup and handler setup. This exercises one interned DC hook pair and one XRay function with two sleds. [Isolated controller samples](api.csv) · [First enable](first-enable.csv)

The guest counter runs at 24 MHz, one tick per 41.7 ns. Individual idle DC toggles approach the clock's resolution. Timing an entire loop and dividing by the number of real state changes gave DC **5.8, 22.8, 28.8 ns/toggle** with zero, one and three callers. XRay gave **1.64, 1.49, 1.54 µs/toggle**. These are back-to-back throughput costs, averaged across enable and disable. The caller rarely has time to settle into either state in that experiment. [Amortized toggle series](amortized.csv) · [Clock calibration](clock.csv)

**First call after a handoff.** The caller warms the starting state, pauses while the controller changes it, then resumes on a separate signal. A matched sham warms the destination state and uses the same two handshakes and 15 µs delay. For each block we subtracted mean sham burst time from mean real burst time, then took the median of nine block differences. For one call, DC added **17.2 ns after enable and 8.3 ns after disable**. XRay added **67.6 and 38.4 ns**. Each block contained 256 real and 256 sham trials per direction and burst size. All nine block differences were positive for these four one-call cells. Each estimate is an average across many trials on a quantized clock. The pause deliberately excludes work a continuously running caller may perform during patching. [All restart estimates](restart.csv) · [Individual blocks](restart-blocks.csv)

**Caller already running.** In a separate experiment, we timed batches of 128 calls continuously. Relative to later batches in the destination state, the first full batch beginning after the API returned had a median excess of approximately zero for both techniques with one caller. Enable p95 was +126 ns per batch for DC and +541 ns for XRay. Corresponding sham p95 was +42 ns for both. The earlier campaign gave +207 ns and +208 ns for real enables, so the magnitude of this tail varied. Batch timing averages across calls and can miss disruption before the API returns. [Batch samples and coverage](caller-batches.csv)

**When the state became observable.** Another run used an entry counter and timestamped the first completed call showing the new state. With one caller, DC enable/disable was observed **292/167 ns from API start**, or **125/42 ns after API return**, at the median. XRay enable and disable were each observed **1.375 µs from API start**, roughly **1 µs before return**. The observer measures completion of a call and its observation overhead. Of 2,304 worker-transition observations, two reached the end of the observation window with no witness, both with three DC callers. The raw samples cannot distinguish scheduling delay from other causes. [Visibility distributions](visibility.csv)

**Repeated switching.** With one caller and a 100 µs dwell after each toggle, DC delivered **1.20 ns/call** and XRay **1.46 ns/call** in elapsed wall time. Half the elapsed time was spent in each state. Estimate the expected rate by weighting steady on/off *call rates* by time in each state. The median block-level throughput shortfall was **0.2% DC and 0.5% XRay**, within the variation of the controls. At maximum switching speed the controller achieved **10.3 million DC toggles/s and 0.68 million XRay toggles/s** in this timed loop. Caller throughput fell substantially relative to the weighted steady rates. At that speed the two techniques experience different toggle rates, and API-return timestamps only approximate the state duty cycle for XRay. [Caller throughput, toggle rates and duty cycle](throughput.csv) · [Within-block throughput differences](throughput-loss.csv)

## Signatures, recorder work and target diversity

![Steady-state enabled cost for different signatures and a shared recorder](enabled.png)

**Argument count.** The first sweep made every argument contribute to the result. For eight doubles, DC rose to 5.95 ns/call while the plain body already took 3.93 ns. We repeated the experiment with the arithmetic fixed within each register class. An input-only inline-assembly constraint kept every argument live at the body without adding instructions. DC took **2.57 → 2.82 ns** from one to eight integers and **2.56 → 3.03 ns** from one to eight doubles. XRay stayed around **17 ns**. The eight-double DC guard saves four pairs of FP registers in the disassembly. Relative to its matching plain function, DC's median within-block overhead was **1.83 ns for one double and 1.86 ns for eight**. Register preservation is observable, but these timings alone cannot attribute the gap between techniques to any one instruction sequence. [Fixed-body sweep](fixed.csv) · [Paired differences](paired-fixed.csv)

**Return values.** Void, integer, double, two integers, and four doubles returned as an aggregate all gave DC medians between **2.57 and 2.65 ns/call**. XRay ranged from **16.75 to 17.32 ns**. All returned fields were consumed, and results were independently checked against the plain implementation. The four-double guard emitted the expected FP preservation code. These cases use register returns; a memory-returned object is a different ABI case. [Steady-state matrix](steady.csv)

**Same recorder on both sides.** Single-integer target, two events per complete call. Entry and exit dispatch to a common non-inlined recorder with the actual function ID and event kind. The 1,024-entry thread-local ring stays warm and overwrites old entries.

| Median CPU ns/call | Dynamic-control | XRay | Within-block XRay minus DC |
|---|---:|---:|---:|
| Empty callbacks | 2.57 | 17.05 | 14.48 |
| Append two records | 3.30 | 16.96 | 13.78 |
| Read counter and append twice | 18.22 | 28.62 | 10.42 |

The timestamp operation was AArch64 `isb; mrs cntvct_el0` at each event. The paired gap remained with real buffer writes and decreased with timestamping. A hot overwriting ring isolates the recording path; production buffer rotation, flushing and backpressure would add more work. [Paired per-block comparisons](paired-steady.csv)

**Active target set.** Each mechanism used the same indirect caller and target schedule. With 256 shuffled functions, plain took **5.59 ns**, DC disabled **6.69 ns**, DC enabled **10.00 ns**, XRay enabled **23.07 ns**. Calling the *same compiler-generated DC guards directly* took **8.15 ns**. The median paired difference between dispatch and direct guard was **1.90 ns/call**, versus effectively zero for one hot scalar function. The shrinking benefit of predictable dispatch is consistent with the results. The experiment also changes instruction footprint and layout, so it cannot identify branch prediction as the sole cause. [Target-set results](steady.csv) · [Direct-guard comparisons](paired-steady.csv)

## Evidence and replication

The reported campaign contains 1,080 main and 486 fixed-arithmetic measurements, with 2,097,152 calls per cell in each of nine blocks. Each block shuffles the steady-state cells. The toggle experiments use separate processes and separate observers for timing, visibility and handoffs. Slow trials remain in the data. The runtime suite and plugin smoke tests passed. The harness verified return values, function IDs, callback direction and callback counts, all 256 target functions, XRay patch status, the ELF sled map and the presence of the expected guard instructions.

The initial campaign and the full rerun agreed on the first resumed call. Initial DC enable/disable estimates were 16.6/9.4 ns and XRay estimates were 65.1/37.5 ns. VM scheduling had a larger effect on the tails. Measurements here apply to this Linux guest, this LLVM build, warm empty-hook toggles and these target shapes.

[Reproduction commands](../../../bench/matrix/README.md)

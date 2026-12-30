SM 6.10 LinAlg: two silent bias issues on AMD RDNA4
===================================================

(Version française : [README_fr.md](README_fr.md))

Minimal repro for two driver issues with the retail HLSL LinAlg Matrix API (`dx/linalg.h`, `MatrixScope::Thread`), all F16.
Both give plausible wrong values: no NaN, no error message, no device removal.

- **Issue A: a constant bias is ignored.** `MultiplyAdd` with a bias known at compile time behaves as if the bias
  were 0 when the matrix has 32 or 64 rows. With 16 rows it is correct, except with `[WaveSize(64)]`.
- **Issue B: a bias added after `Multiply` is scrambled** when the result feeds a second matrix-vector product.
  The error repeats every 32 threads (every 64 with `[WaveSize(64)]`).

## Workarounds

**One rule avoids both: pass the bias to `MultiplyAdd`, and read it from a buffer or a constant buffer.**
Verified on RX 9060 XT, driver 26.20.12.04.

| Bug | Workaround | Cost / notes |
|---|---|---|
| **A.** Constant bias ignored | Read the bias from a buffer or a constant buffer, never from a compile-time constant. If it must stay in the shader: `b[i] = BIAS[i] + (half)zero`, where `zero` is a 0 read from a constant buffer. | Buffer or constant buffer: no measurable cost. Constant + 0: same time with 32 and 64 neurons per layer, but 0.32 ms instead of 0.22 with 16 (one measurement). |
| **B.** Bias added after `Multiply` scrambled | Replace `Multiply(W, x) + b` with `MultiplyAdd(W, x, b)`, with `b` read as for A (a constant `b` would trigger A). | No measurable cost. |
| **A and B with `[WaveSize(64)]`** | Same rule, and the **input vector** must not be a compile-time constant either. Simplest: do not force `[WaveSize(64)]`. | With 64, checked on one layer only: see [WaveSize](#wavesize). |

With the default wave size, these fixes were checked on a small network with 16, 32 and 64 neurons per layer: 0 pixels out of
2,073,600 outside a 2 % tolerance.

These do **not** fix issue B (output bit-identical to the wrong one):
- `MultiplyAdd` with a zero bias, then + bias;
- a bias read at an index that depends on the thread;
- the addition done in FP32.

The same API has two other bugs, a crash and wrong values with incomplete thread blocks:
[their workarounds](https://github.com/Anthropia-tool/amd-rdna4-linalg-thread-issue#workarounds).

## Link with Intel TSNC

- We rewrote the decoder of Intel's TSNC SDK with LinAlg. It gives correct results only with the workarounds above.
- TSNC itself does not use LinAlg today, so it is not affected. It would be if it switched to LinAlg.

## Tested configuration

Tested on: Radeon RX 9060 XT (RDNA4, 0x7590), AMD Software 26.20.12.04 (driver 32.0.32012.4004),
Agility SDK 1.621.0, DXC 1.10.2611, Windows 11 (build 26300).

Scope: seen with AMD's Windows driver. Linux is not tested: there, D3D12 programs go through vkd3d-proton and usually the
Mesa RADV driver, which has a different shader compiler, so the result may differ.

Issue B may be the same as a problem independently reported to AMD: a thread-scope `Multiply` result with its 8-element halves
swapped between lanes 16 apart, when it also feeds a second `Multiply`
([comment in intel/tsnc issue #10](https://github.com/intel/tsnc/issues/10#issuecomment-8047552344)).

## Run it

- Without building: `prebuilt\run_all.bat`.
- From source: `build.bat` in an "x64 Native Tools Command Prompt for VS" (needs DXC 1.10.2611), then `run_all.bat`.

Developer Mode is not needed. Each case runs one group of 64 threads, all active, all computing the same thing.
The data are small integers, exact in F16, so the exact result is known and any difference is an error.

| case | what it does | wrong values |
|---|---|---|
| `A_ConstantBias32` | `MultiplyAdd`, 32 rows, constant bias | **2048 of 2048**, all equal to the result with bias = 0 |
| `A_ConstantBias16` | same with 16 rows | 0 of 1024 |
| `A_BufferBias32` | 32 rows, bias read from a buffer | 0 of 2048 |
| `A_ConstantPlusZero32` | 32 rows, constant bias + a 0 read from a constant buffer | 0 of 2048 |
| `B_MultiplyThenAdd` | `y = Multiply(W, z) + b`, then `MultiplyAdd(W, y, 1)` | **992 of 1024**; all 1024 equal to the "scrambled bias" prediction |
| `B_MultiplyAdd` | same chain, `y = MultiplyAdd(W, z, b)` | 0 of 1024 |
| `B_PlainLoops` | as `B_MultiplyThenAdd`, second product in plain F16 loops | 0 of 1024 |

Full output: [output_rx9060xt.txt](output_rx9060xt.txt). In `B_MultiplyThenAdd`, threads 0 and 16 print different values
although they compute the same thing.

## The scrambled bias (issue B)

The products are right; only the bias is wrong. Within each group of 16 components:

| threads of each block of 32 | components 0-7 get | components 8-15 get |
|---|---|---|
| expected, all threads | `b[0..7]` | `b[8..15]` |
| 0 to 15 | `b[0..7]` | `b[0..7]` |
| 16 to 31 | `b[8..15]` | `b[8..15]` |

The half of the bias seems to be chosen by the thread index instead of the component index.
With one evaluation per pixel, this gives a pattern that repeats every 32 pixels.

## WaveSize

Everything else in this file was measured without a `WaveSize` attribute: the driver then picks 32 (checked with
`WaveGetLaneCount()`). Same GPU and driver, same groups of 64 active threads, wrong values per case (shader variants not
included here):

| case | no attribute or `[WaveSize(32)]` | `[WaveSize(64)]`, constant input | `[WaveSize(64)]`, non-constant input |
|---|---|---|---|
| `A_ConstantBias32` | 2048 of 2048 | 1984 of 2048 | 2048 of 2048 |
| `A_ConstantBias16` | 0 of 1024 | **960 of 1024** | **1024 of 1024** |
| `A_BufferBias32` | 0 of 2048 | **1856 of 2048** | 0 of 2048 |
| `A_ConstantPlusZero32` | 0 of 2048 | **1856 of 2048** | 0 of 2048 |
| `B_MultiplyThenAdd` | 992 of 1024 | 1024 of 1024 | 1024 of 1024 |
| `B_MultiplyAdd` | 0 of 1024 | **1024 of 1024** | **1024 of 1024** |
| `B_PlainLoops` | 0 of 1024 | **1024 of 1024** | 0 of 1024 |

"Constant input" is the shader of this repository, where the input vector is itself a compile-time constant. "Non-constant input"
adds a 0 read from a constant buffer to it. With 32, both give the same results.

- `[WaveSize(32)]` changes nothing.
- **Issue A is wider with 64:** the constant bias is also ignored with 16 rows, and a constant input vector is read as 0. That is why
  the control cases fail too. `B_MultiplyAdd` stays wrong with a non-constant input because the bias of its second layer is a constant.
- **Issue B has another pattern with 64:** it repeats every 64 threads, in slices of 4 components instead of 8. Each slice is repeated
  four times to fill the 16 components:

| threads | wave size 32: bias received | wave size 64: bias received |
|---|---|---|
| 0 to 15 | `b[0..7]`, twice | `b[0..3]`, four times |
| 16 to 31 | `b[8..15]`, twice | `b[4..7]`, four times |
| 32 to 47 | `b[0..7]`, twice | `b[8..11]`, four times |
| 48 to 63 | `b[8..15]`, twice | `b[12..15]`, four times |

In both cases, each block of 16 threads receives one slice of 256 / (wave size) components.

**Chain without any constant (added 30/12):** input and both biases read from buffers, second layer `MultiplyAdd(W, y, b2)` in both runs, only the first layer changed. Wrong values out of 1024:

| first layer | no attribute (32) | `[WaveSize(32)]` | `[WaveSize(64)]` |
|---|---:|---:|---:|
| `MultiplyAdd(W, z, b1)` | 0 | 0 | 0 |
| `Multiply(W, z) + b1` | 992 | 992 | 1024 |

So the workaround (bias from a buffer, passed to `MultiplyAdd`) also holds at Wave64, and issue B appears without issue A, with the same slices as above. Repeated with `b2 = 1..16` and 10 runs per case: identical results.

## Effect on a small network

MLP 16 -> L -> L -> 16 (ReLU), random weights, 1920x1080 evaluations, all 16 outputs of every pixel compared with an
FP32 computation on the CPU that starts from the same F16 numbers. Mean error, relative to the mean output magnitude
(measured with a separate benchmark, not included here):

| how the bias is given | L = 16 | L = 32 | L = 64 | period |
|---|---|---|---|---|
| `MultiplyAdd`, bias from a buffer or a constant buffer | 0.07 % | 0.05 % | 0.07 % | none |
| `MultiplyAdd`, constant bias | 0.07 % | **21.4 %** | **22.3 %** | none |
| `Multiply`, then + bias (constant or from a buffer) | **30.8 %** | **22.4 %** | **22.9 %** | **32 pixels** |
| `MultiplyAdd`, constant bias + a 0 read from a constant buffer | 0.07 % | 0.05 % | 0.07 % | none |

The first row is normal F16 rounding. Ten runs in a row give bit-identical results in every case.

## What is established

Issue A
- With one layer, the bias actually added is 0 for every thread and every row. Seen with matrices 32x16, 32x32, 64x16
  and 64x64 (rows x columns); not seen with 16x16, 16x32 and 16x64
  (with the default wave size).
- In the network, setting the hidden-layer biases to 0 on the CPU gives the GPU output back, to F16 precision.
- The DXIL is correct: the bias constants are in the `linAlgMatVecMulAdd` call. The loss happens in the driver.

Issue B
- The rule above gives exactly the wrong integers of `B_MultiplyThenAdd`, for all 64 threads. It also reproduces the wrong
  network outputs at L = 16, 32 and 64, to F16 precision.
- It needs two matrix-vector products. One layer alone is correct, a bias added after the last layer is correct, and
  chained `Multiply` calls without bias are correct.
- A chain where only one of the two products uses LinAlg is correct.
- The DXIL is correct (`linAlgMatVecMul`, `fadd`, `linAlgMatVecMul`). `-Od`, `-HV 2021` or `202x`, `precise` and
  component-by-component additions all give the same error.

## What is not established

- The exact place in the driver. The rule for issue B is deduced from the outputs, not read in the driver's code.
- The row count where issue A starts, between 16 and 32. Only 16, 32 and 64 were tested.
- Whether wave scope, FP8 matrices, Vulkan or Linux drivers are affected.

## Limits

One GPU, one driver version, one random draw of weights for the network. The network figures cover every pixel; the
one-layer and chained cases of that benchmark were checked on its first 262,144 pixels, and the rule for issue B on the
first 65,536.

## Files

- `shaders_bias.hlsl` : the seven cases (two wrong, five controls)
- `repro.cpp` : standalone D3D12 program, no framework; computes the exact result and compares
- `build.bat`, `run_all.bat` : build everything; run every case, each in its own process
- `output_rx9060xt.txt` : output of `run_all.bat` on the system above
- `prebuilt/` : `repro.exe`, the `.cso` files, their DXIL disassembly, and `D3D12Core.dll` (Agility SDK 1.621.0)

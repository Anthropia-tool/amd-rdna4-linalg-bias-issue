// Bias issues with thread-scope LinAlg (all F16) on AMD RDNA4. See README.md.
// One group of 64 threads, all active, all computing the same thing. Every thread writes its result to u0[thread * 32 + row].
//   t0: matrix W, 32 rows x 16 columns of F16 integers in [-2, 2], 32-byte rows (cases with 16 rows use the first 16)
//   t1: bias b[i] = i + 1 as floats        b0: zero = 0, a value the compiler does not know
#include <dx/linalg.h>
using namespace dx::linalg;
cbuffer Constants : register(b0) { uint zero; };
ByteAddressBuffer matrixData : register(t0);
StructuredBuffer<float> biasData : register(t1);
RWStructuredBuffer<float> output : register(u0);

typedef vector<half, 16> half16;
typedef vector<half, 32> half32;
typedef Matrix<ComponentType::F16, 16, 16, MatrixUse::A, MatrixScope::Thread> M16;
typedef Matrix<ComponentType::F16, 32, 16, MatrixUse::A, MatrixScope::Thread> M32;
static const half B[32] = { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31, 32 };

M16 load16() { return M16::Load<MatrixLayout::RowMajor>(matrixData, 0, 32); }
M32 load32() { return M32::Load<MatrixLayout::RowMajor>(matrixData, 0, 32); }
half16 input() { half16 z; [unroll] for (uint k = 0; k < 16; k++) z[k] = (half)((float)(k % 5) - 2.0); return z; }
half16 bufferBias16() { half16 b; [unroll] for (uint i = 0; i < 16; i++) b[i] = (half)biasData[i]; return b; }
void write16(uint t, half16 r) { [unroll] for (uint i = 0; i < 16; i++) output[t * 32 + i] = r[i]; }
void write32(uint t, half32 r) { [unroll] for (uint i = 0; i < 32; i++) output[t * 32 + i] = r[i]; }

// ---- Issue A: r = W * z + b. A bias known at compile time is ignored with 32 rows. ----
[numthreads(64, 1, 1)]
void A_ConstantBias32(uint t : SV_GroupThreadID)        // WRONG
{
    half32 b; [unroll] for (uint i = 0; i < 32; i++) b[i] = B[i];
    write32(t, MultiplyAdd<half>(load32(), input(), b));
}
[numthreads(64, 1, 1)]
void A_ConstantBias16(uint t : SV_GroupThreadID)        // correct: same code with 16 rows
{
    half16 b; [unroll] for (uint i = 0; i < 16; i++) b[i] = B[i];
    write16(t, MultiplyAdd<half>(load16(), input(), b));
}
[numthreads(64, 1, 1)]
void A_BufferBias32(uint t : SV_GroupThreadID)          // correct: bias read from a buffer
{
    half32 b; [unroll] for (uint i = 0; i < 32; i++) b[i] = (half)biasData[i];
    write32(t, MultiplyAdd<half>(load32(), input(), b));
}
[numthreads(64, 1, 1)]
void A_ConstantPlusZero32(uint t : SV_GroupThreadID)    // correct: the compiler no longer sees a constant
{
    half32 b; [unroll] for (uint i = 0; i < 32; i++) b[i] = B[i] + (half)zero;
    write32(t, MultiplyAdd<half>(load32(), input(), b));
}

// ---- Issue B: y = W * z + b, then r = W * y + 1. The bias of the first layer is scrambled if it is added after Multiply. ----
half16 layer2(half16 y) { return MultiplyAdd<half>(load16(), y, (half16)1.0); }
[numthreads(64, 1, 1)]
void B_MultiplyThenAdd(uint t : SV_GroupThreadID)       // WRONG
{
    half16 y = Multiply<half>(load16(), input()) + bufferBias16();
    write16(t, layer2(y));
}
[numthreads(64, 1, 1)]
void B_MultiplyAdd(uint t : SV_GroupThreadID)           // correct: same chain, bias given to MultiplyAdd
{
    half16 y = MultiplyAdd<half>(load16(), input(), bufferBias16());
    write16(t, layer2(y));
}
[numthreads(64, 1, 1)]
void B_PlainLoops(uint t : SV_GroupThreadID)            // correct: same chain, second product in plain F16 loops
{
    half16 y = Multiply<half>(load16(), input()) + bufferBias16(), r;
    [unroll] for (uint i = 0; i < 16; i++) {
        half s = 1;
        [unroll] for (uint k = 0; k < 16; k++) s += matrixData.Load<half>(i * 32 + k * 2) * y[k];
        r[i] = s;
    }
    write16(t, r);
}

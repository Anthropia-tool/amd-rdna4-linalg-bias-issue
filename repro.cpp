// Minimal D3D12 program for two bias issues with thread-scope LinAlg (SM 6.10) on AMD RDNA4. See README.md.
// Usage: repro.exe <shader.cso>     (the file name must contain the entry point name, as build.bat does)
// Runs one group of 64 threads on a fresh device and compares every value with the exact integer result, computed here.
// It also counts the values equal to what the suspected fault predicts:
//   issue A: the bias is 0;   issue B: threads 0-15 of each block of 32 get b[0..7] twice, threads 16-31 get b[8..15] twice.
#include <windows.h>
#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>
#include <DirectXPackedVector.h>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>
using Microsoft::WRL::ComPtr;

extern "C" {
__declspec(dllexport) extern const UINT D3D12SDKVersion = 621; // Agility SDK 1.621.0
__declspec(dllexport) extern const char *D3D12SDKPath   = ".\\";
}
#define CHECK(x)                                                                        \
    do {                                                                                \
        HRESULT hr_ = (x);                                                              \
        if (FAILED(hr_)) {                                                              \
            std::printf("FAILED 0x%08X at line %d: %s\n", (unsigned)hr_, __LINE__, #x); \
            return 2;                                                                   \
        }                                                                               \
    } while (0)

static ComPtr<ID3D12Resource> buffer(ID3D12Device *dev, UINT64 size, D3D12_HEAP_TYPE heap, D3D12_RESOURCE_STATES state,
    D3D12_RESOURCE_FLAGS flags, void const *data)
{
    D3D12_HEAP_PROPERTIES hp{heap};
    D3D12_RESOURCE_DESC   d{};
    d.Dimension        = D3D12_RESOURCE_DIMENSION_BUFFER;
    d.Width            = size;
    d.Height           = 1;
    d.DepthOrArraySize = 1;
    d.MipLevels        = 1;
    d.SampleDesc.Count = 1;
    d.Layout           = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    d.Flags            = flags;
    ComPtr<ID3D12Resource> r;
    if (FAILED(dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &d, state, nullptr, IID_PPV_ARGS(&r)))) return nullptr;
    void *p = nullptr;
    if (data && SUCCEEDED(r->Map(0, nullptr, &p))) {
        std::memcpy(p, data, (size_t)size);
        r->Unmap(0, nullptr);
    }
    return r;
}

int main(int argc, char **argv)
{
    if (argc < 2) {
        std::printf("usage: repro.exe <shader.cso>\n");
        return 2;
    }
    std::string const name = argv[1];
    bool const        chain = name.find("B_") != std::string::npos;
    int const         rows  = name.find("32") != std::string::npos ? 32 : 16;
    std::ifstream     in(name, std::ios::binary);
    std::vector<char> code((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    if (code.empty()) {
        std::printf("cannot read %s\n", name.c_str());
        return 2;
    }

    // Data: small integers, exact in F16.
    int      W[32][16], z[16];
    uint16_t halfs[32 * 16];
    float    bias[32];
    uint32_t g = 12345;
    for (int i = 0; i < 32; ++i) {
        bias[i] = (float)(i + 1);
        for (int k = 0; k < 16; ++k) {
            g                 = g * 1664525u + 1013904223u;
            W[i][k]           = (int)((g >> 24) % 5) - 2;
            halfs[16 * i + k] = DirectX::PackedVector::XMConvertFloatToHalf((float)W[i][k]);
        }
    }
    for (int k = 0; k < 16; ++k) z[k] = k % 5 - 2;
    // Exact result for one row, with a given first-layer bias.
    auto exact = [&](int row, int const *b) {
        int y[32];
        for (int i = 0; i < rows; ++i) {
            y[i] = b[i];
            for (int k = 0; k < 16; ++k) y[i] += W[i][k] * z[k];
        }
        if (!chain) return y[row];
        int r = 1;
        for (int k = 0; k < 16; ++k) r += W[row][k] * y[k];
        return r;
    };

    ComPtr<IDXGIFactory6> fac;
    CHECK(CreateDXGIFactory2(0, IID_PPV_ARGS(&fac)));
    ComPtr<IDXGIAdapter1> ad;
    CHECK(fac->EnumAdapterByGpuPreference(0, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, IID_PPV_ARGS(&ad)));
    DXGI_ADAPTER_DESC1 ades{};
    ad->GetDesc1(&ades);
    LARGE_INTEGER umd{};
    ad->CheckInterfaceSupport(__uuidof(IDXGIDevice), &umd);
    ComPtr<ID3D12Device> dev;
    CHECK(D3D12CreateDevice(ad.Get(), D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&dev)));
    std::printf("Adapter: %ls (device 0x%04X), driver %u.%u.%u.%u\n", ades.Description, ades.DeviceId, HIWORD(umd.HighPart),
        LOWORD(umd.HighPart), HIWORD(umd.LowPart), LOWORD(umd.LowPart));

    D3D12_ROOT_PARAMETER p[4]{};
    p[0].ParameterType             = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    p[0].Constants.Num32BitValues  = 1;
    p[1].ParameterType             = D3D12_ROOT_PARAMETER_TYPE_SRV;
    p[2].ParameterType             = D3D12_ROOT_PARAMETER_TYPE_SRV;
    p[2].Descriptor.ShaderRegister = 1;
    p[3].ParameterType             = D3D12_ROOT_PARAMETER_TYPE_UAV;
    D3D12_ROOT_SIGNATURE_DESC rsd{4, p, 0, nullptr, D3D12_ROOT_SIGNATURE_FLAG_NONE};
    ComPtr<ID3DBlob>          blob, err;
    CHECK(D3D12SerializeRootSignature(&rsd, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &err));
    ComPtr<ID3D12RootSignature> rs;
    CHECK(dev->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&rs)));
    D3D12_COMPUTE_PIPELINE_STATE_DESC pd{};
    pd.pRootSignature     = rs.Get();
    pd.CS.pShaderBytecode = code.data();
    pd.CS.BytecodeLength  = code.size();
    ComPtr<ID3D12PipelineState> pso;
    CHECK(dev->CreateComputePipelineState(&pd, IID_PPV_ARGS(&pso)));

    UINT64 const outSize = 64 * 32 * 4;
    auto matrix = buffer(dev.Get(), sizeof halfs, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ, D3D12_RESOURCE_FLAG_NONE, halfs);
    auto biases = buffer(dev.Get(), sizeof bias, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ, D3D12_RESOURCE_FLAG_NONE, bias);
    auto out    = buffer(dev.Get(), outSize, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, nullptr);
    auto rb     = buffer(dev.Get(), outSize, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_FLAG_NONE, nullptr);
    if (!matrix || !biases || !out || !rb) {
        std::printf("buffer creation failed\n");
        return 2;
    }
    ComPtr<ID3D12CommandQueue>        q;
    ComPtr<ID3D12CommandAllocator>    al;
    ComPtr<ID3D12GraphicsCommandList> cl;
    D3D12_COMMAND_QUEUE_DESC          qd{D3D12_COMMAND_LIST_TYPE_DIRECT};
    CHECK(dev->CreateCommandQueue(&qd, IID_PPV_ARGS(&q)));
    CHECK(dev->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&al)));
    CHECK(dev->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, al.Get(), pso.Get(), IID_PPV_ARGS(&cl)));
    cl->SetComputeRootSignature(rs.Get());
    cl->SetComputeRoot32BitConstant(0, 0, 0);
    cl->SetComputeRootShaderResourceView(1, matrix->GetGPUVirtualAddress());
    cl->SetComputeRootShaderResourceView(2, biases->GetGPUVirtualAddress());
    cl->SetComputeRootUnorderedAccessView(3, out->GetGPUVirtualAddress());
    cl->Dispatch(1, 1, 1);
    D3D12_RESOURCE_BARRIER b{};
    b.Type                   = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition.pResource   = out.Get();
    b.Transition.StateBefore = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    b.Transition.StateAfter  = D3D12_RESOURCE_STATE_COPY_SOURCE;
    b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    cl->ResourceBarrier(1, &b);
    cl->CopyBufferRegion(rb.Get(), 0, out.Get(), 0, outSize);
    CHECK(cl->Close());
    ID3D12CommandList *lists[] = {cl.Get()};
    q->ExecuteCommandLists(1, lists);
    ComPtr<ID3D12Fence> fe;
    CHECK(dev->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fe)));
    CHECK(q->Signal(fe.Get(), 1));
    HANDLE ev = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    CHECK(fe->SetEventOnCompletion(1, ev));
    if (WaitForSingleObject(ev, 10000) != WAIT_OBJECT_0) {
        std::printf("GPU timeout\n");
        return 2;
    }
    CHECK(dev->GetDeviceRemovedReason());

    float *r = nullptr;
    CHECK(rb->Map(0, nullptr, (void **)&r));
    int wrong = 0, predicted = 0;
    for (int t = 0; t < 64; ++t) {
        int right[32], fault[32];
        for (int i = 0; i < 32; ++i) {
            right[i] = i + 1;
            fault[i] = chain ? (t % 32 < 16 ? i % 8 : 8 + i % 8) + 1 : 0;
        }
        for (int i = 0; i < rows; ++i) {
            wrong += r[t * 32 + i] != (float)exact(i, right);
            predicted += r[t * 32 + i] == (float)exact(i, fault);
        }
        if (t == 0 || t == 16) {
            std::printf("thread %2d, GPU/exact:", t);
            for (int i = 0; i < rows; ++i) std::printf(" %g/%d", (double)r[t * 32 + i], exact(i, right));
            std::printf("\n");
        }
    }
    std::printf("wrong values: %d of %d", wrong, 64 * rows);
    if (wrong) std::printf(" (%d equal to the suspected fault: %s)", predicted, chain ? "scrambled bias" : "bias = 0");
    std::printf("\n");
    rb->Unmap(0, nullptr);
    return wrong ? 1 : 0;
}

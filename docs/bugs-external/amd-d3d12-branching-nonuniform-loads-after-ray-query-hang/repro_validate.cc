// Runs DXC's validator, from dxil.dll, over DXIL containers named on the command line, and prints its verdict on each.
//
//     validate.exe <container.dxil>...
//
// Exit code 0 where every container passes, 1 where one does not, 4 where the validator did not load.

#include <windows.h>
#include <dxc/dxcapi.h>
#include <wrl/client.h>

#include <cstdio>
#include <fstream>
#include <iterator>
#include <vector>

using Microsoft::WRL::ComPtr;

int main(int argc, char** argv)
{
    auto const dll = LoadLibraryA("dxil.dll");
    auto const compiler_dll = LoadLibraryA("dxcompiler.dll");
    if (dll == nullptr || compiler_dll == nullptr)
    {
        std::printf("dxil.dll or dxcompiler.dll did not load\n");
        return 4;
    }
    auto const create_validator = reinterpret_cast<DxcCreateInstanceProc>(GetProcAddress(dll, "DxcCreateInstance"));
    auto const create = reinterpret_cast<DxcCreateInstanceProc>(GetProcAddress(compiler_dll, "DxcCreateInstance"));
    ComPtr<IDxcValidator> validator;
    ComPtr<IDxcUtils> utils;
    if (FAILED(create_validator(CLSID_DxcValidator, IID_PPV_ARGS(&validator))) || FAILED(create(CLSID_DxcUtils, IID_PPV_ARGS(&utils))))
    {
        std::printf("no validator\n");
        return 4;
    }
    auto failed = false;
    for (int i = 1; i < argc; ++i)
    {
        std::ifstream file(argv[i], std::ios::binary);
        auto const bytes = std::vector<char>(std::istreambuf_iterator<char>(file), {});
        ComPtr<IDxcBlobEncoding> blob;
        utils->CreateBlob(bytes.data(), UINT32(bytes.size()), 0, &blob);
        ComPtr<IDxcOperationResult> outcome;
        if (FAILED(validator->Validate(blob.Get(), DxcValidatorFlags_InPlaceEdit, &outcome)))
        {
            std::printf("%s: the validator did not run\n", argv[i]);
            failed = true;
            continue;
        }
        HRESULT status = S_OK;
        outcome->GetStatus(&status);
        if (SUCCEEDED(status))
        {
            std::printf("%s: valid\n", argv[i]);
            continue;
        }
        failed = true;
        ComPtr<IDxcBlobEncoding> errors;
        outcome->GetErrorBuffer(&errors);
        std::printf("%s: INVALID\n%.*s\n", argv[i], errors ? int(errors->GetBufferSize()) : 0, errors ? static_cast<char const*>(errors->GetBufferPointer()) : "");
    }
    return failed ? 1 : 0;
}

# NVIDIA NGX: initializing fails with a platform error until the process has called D3D12CreateDevice once

**Status:** fixed by the Agility SDK 1.621.0, where `run.py` passes on the same machine and driver (2026-12-03); never filed, never worked around.
**Affects:** NGX from the DLSS SDK 310.9.1 with the NGX core of drivers 610.88 (32.0.16.1088) and 621.47 (32.0.16.2147), GeForce RTX 5080, Windows Insider build 26300, D3D12 Agility SDK 1.620.1.
**Found by:** the shaped-rendering DLSS member reporting Ray Reconstruction unavailable once the Agility SDK was fetched, and SVGF reconstructing instead.

## What happens

`NVSDK_NGX_D3D12_Init_with_ProjectID` returns `NVSDK_NGX_Result_FAIL_PlatformError` (`0xbad00002`) in a process that has never called `D3D12CreateDevice`.
NGX finds its core in the driver store as usual, then logs `NGXGetPath failed to obtain path to models` and gives up.
Once `D3D12CreateDevice` was called, NGX goes on to `using path for models: C:\ProgramData\NVIDIA\NGX\models` and initializes.

A process using the Agility SDK through its device factory is exactly such a process:
it makes every device with `ID3D12DeviceFactory::CreateDevice` and never calls the global entry point.

## The trigger

Each row is a fresh process that makes one device on the RTX 5080 and initializes NGX on it.

| what the process does first | device made by | NGX |
|---|---|---|
| nothing | `D3D12CreateDevice`, system runtime | initializes |
| nothing | `D3D12GetInterface(CLSID_D3D12DeviceFactory)->CreateDevice`, system runtime | initializes |
| nothing | `CreateDeviceFactory(<Agility bin>)->CreateDevice` | `0xbad00002` |
| `D3D12CreateDevice` asked with no device to return | `CreateDeviceFactory(<Agility bin>)->CreateDevice` | initializes |
| `D3D12CreateDevice` on WARP, the device released at once | `CreateDeviceFactory(<Agility bin>)->CreateDevice` | initializes |
| `LoadLibrary` of the system's `D3D12Core.dll` | `CreateDeviceFactory(<Agility bin>)->CreateDevice` | `0xbad00002` |
| nothing, exporting `D3D12SDKVersion` and `D3D12SDKPath` | `D3D12CreateDevice`, Agility runtime | initializes |
| nothing, exporting both | `CreateDeviceFactory(.\D3D12\)->CreateDevice`, Agility runtime | `0xbad00002` |

So the bug needs exactly one thing: **no call to `D3D12CreateDevice` before NGX initializes.**

- A device factory is not the trigger: the system runtime's own factory makes a device NGX accepts, since its creation goes through the global path.
- The Agility runtime is not the trigger: its device from `D3D12CreateDevice` is accepted, and so is its factory's once the global path ran.
- The call needs to make nothing: asking whether a device could be made is enough, and so is a device on another adapter that is released at once.
- Loading the system runtime's DLL is not enough: the call through `D3D12CreateDevice` is what NGX depends on.

## Why it is not our bug

`repro.cc` is D3D12, DXGI, the Agility SDK's headers and NVIDIA's NGX library, and the C++ standard library.
It makes one device and calls `NVSDK_NGX_D3D12_Init_with_ProjectID` on it; what it does beforehand is a single D3D12 call or none.
The device NGX gets is a valid `ID3D12Device` on the right adapter in every row, and the device factory is the Agility SDK's documented way to choose a runtime from a library.
That NGX's result depends on an unrelated call the process may or may not have made earlier, one that creates nothing, can only be state inside NVIDIA's library or driver.

## Reproducing it

    uv run run.py [--agility <install>] [--dlss <install>]

It builds `repro.cc` twice with clang-cl into one stable directory under the temp folder: once plain, and once exporting the SDK version, beside a copy of the Agility runtime in `D3D12\`.
`--agility` is a directory holding the Agility SDK's `include/` and `bin/`; it defaults to this repository's `extern/agility/.install`.
`--dlss` is a directory holding the DLSS SDK's `include/` and `lib/`; it defaults to this repository's `extern/dlss/.install`.
It exits 1 when NGX fails on the Agility factory's device alone and initializes once `D3D12CreateDevice` was asked first, and 0 when it initializes anyway.
On the machine above it prints, trimmed:

```
system runtime, D3D12CreateDevice:                       ngx=0x00000001 runtime=system
system runtime, global device factory:                   ngx=0x00000001 runtime=system
Agility runtime, device factory:
    ngx: [NGXGetPath:997] error: NGXGetPath failed to obtain path to models
                                                         ngx=0xbad00002 runtime=...\agility\.install\bin\D3D12Core.dll
Agility runtime, device factory, after D3D12CreateDevice asked with no device to return:
                                                         ngx=0x00000001 runtime=...\agility\.install\bin\D3D12Core.dll
Agility runtime, device factory, after a WARP device of D3D12CreateDevice, released:
                                                         ngx=0x00000001 runtime=...\agility\.install\bin\D3D12Core.dll
Agility runtime, device factory, after LoadLibrary of the system D3D12Core.dll:
    ngx: [NGXGetPath:997] error: NGXGetPath failed to obtain path to models
                                                         ngx=0xbad00002 runtime=...\agility\.install\bin\D3D12Core.dll
Agility runtime, exported D3D12SDKVersion, D3D12CreateDevice:
                                                         ngx=0x00000001 runtime=...\D3D12\D3D12Core.dll
Agility runtime, exported D3D12SDKVersion, device factory on the same D3D12Core:
    ngx: [NGXGetPath:997] error: NGXGetPath failed to obtain path to models
                                                         ngx=0xbad00002 runtime=...\D3D12\D3D12Core.dll
reproduced: NGX fails on the Agility device factory's device (0xbad00002) until D3D12CreateDevice was asked once
```

`repro.exe` also takes the arms by hand; the header comment of `repro.cc` lists them.
`REPRO_NGX_VERBOSE=1` logs NGX verbosely.

## What to re-check after an update

Run `run.py` after a driver update and after a DLSS SDK update: NGX's core comes from the driver store, so either can change the verdict.

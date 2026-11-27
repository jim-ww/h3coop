#include "Focus.h"

#include "Logging.h"

#include <MinHook.h>
#include <Windows.h>

#include <cstdint>
#include <cstring>

namespace {
    // The game reads the keyboard and mouse through DirectInput 8 devices and
    // GetAsyncKeyState, both of which keep working in the background: with
    // both games on one PC every key reached both. All DirectInput devices
    // share dinput8's implementation, so the functions are taken from a
    // device of our own (IDirectInput8W vtable slot 3 CreateDevice;
    // IDirectInputDevice8W slot 9 GetDeviceState, slot 10 GetDeviceData).
    constexpr GUID c_IidDirectInput8W = { 0xBF798031, 0x483A, 0x4DA2, { 0xAA, 0x99, 0x5D, 0x64, 0xED, 0x36, 0x97, 0x00 } };
    constexpr GUID c_SysKeyboard = { 0x6F1D2B61, 0xD5A0, 0x11CF, { 0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00 } };
    constexpr DWORD c_DirectInputVersion = 0x0800;

    using Create_t = HRESULT(WINAPI*)(HINSTANCE, DWORD, const GUID&, void**, void*);
    using CreateDevice_t = HRESULT(__stdcall*)(void* p_Input, const GUID& p_Guid, void** p_Device, void* p_Outer);
    using Release_t = ULONG(__stdcall*)(void* p_Object);
    using GetState_t = HRESULT(__stdcall*)(void* p_Device, DWORD p_Size, void* p_Data);
    using GetData_t = HRESULT(__stdcall*)(void* p_Device, DWORD p_ObjectSize, void* p_Data, DWORD* p_Count, DWORD p_Flags);
    using GetAsyncKeyState_t = SHORT(WINAPI*)(int p_Key);

    GetState_t g_GetState = nullptr;
    GetData_t g_GetData = nullptr;
    GetAsyncKeyState_t g_GetAsyncKeyState = nullptr;

    bool InFront() {
        DWORD s_Process = 0;
        GetWindowThreadProcessId(GetForegroundWindow(), &s_Process);
        return s_Process == GetCurrentProcessId();
    }

    HRESULT __stdcall OnGetState(void* p_Device, DWORD p_Size, void* p_Data) {
        const HRESULT s_Result = g_GetState(p_Device, p_Size, p_Data);
        if (SUCCEEDED(s_Result) && p_Data && !InFront()) {
            memset(p_Data, 0, p_Size);
        }
        return s_Result;
    }

    HRESULT __stdcall OnGetData(void* p_Device, DWORD p_ObjectSize, void* p_Data, DWORD* p_Count, DWORD p_Flags) {
        const HRESULT s_Result = g_GetData(p_Device, p_ObjectSize, p_Data, p_Count, p_Flags);
        if (SUCCEEDED(s_Result) && p_Count && !InFront()) {
            *p_Count = 0;
        }
        return s_Result;
    }

    SHORT WINAPI OnGetAsyncKeyState(int p_Key) {
        return InFront() ? g_GetAsyncKeyState(p_Key) : 0;
    }

    void Hook(void* p_Target, void* p_Detour, void** p_Original, const char* p_Name) {
        if (!p_Target || MH_CreateHook(p_Target, p_Detour, p_Original) != MH_OK || MH_QueueEnableHook(p_Target) != MH_OK) {
            Logger::Warn("[CoopProbe] could not hook {}", p_Name);
        }
    }
}

void Focus::Install() {
    Hook(reinterpret_cast<void*>(GetProcAddress(GetModuleHandleA("user32.dll"), "GetAsyncKeyState")), reinterpret_cast<void*>(&OnGetAsyncKeyState),
         reinterpret_cast<void**>(&g_GetAsyncKeyState), "GetAsyncKeyState");

    const HMODULE s_DirectInput = LoadLibraryA("dinput8.dll");
    const auto s_Create = s_DirectInput ? reinterpret_cast<Create_t>(GetProcAddress(s_DirectInput, "DirectInput8Create")) : nullptr;
    void* s_Input = nullptr;
    void* s_Device = nullptr;
    if (!s_Create || FAILED(s_Create(GetModuleHandleA(nullptr), c_DirectInputVersion, c_IidDirectInput8W, &s_Input, nullptr)) || !s_Input) {
        Logger::Warn("[CoopProbe] could not create DirectInput");
        return;
    }

    auto** s_InputVtable = *reinterpret_cast<void***>(s_Input);
    if (SUCCEEDED(reinterpret_cast<CreateDevice_t>(s_InputVtable[3])(s_Input, c_SysKeyboard, &s_Device, nullptr)) && s_Device) {
        auto** s_DeviceVtable = *reinterpret_cast<void***>(s_Device);
        Hook(s_DeviceVtable[9], reinterpret_cast<void*>(&OnGetState), reinterpret_cast<void**>(&g_GetState), "GetDeviceState");
        Hook(s_DeviceVtable[10], reinterpret_cast<void*>(&OnGetData), reinterpret_cast<void**>(&g_GetData), "GetDeviceData");
        reinterpret_cast<Release_t>(s_DeviceVtable[2])(s_Device);
    }
    reinterpret_cast<Release_t>(s_InputVtable[2])(s_Input);
}

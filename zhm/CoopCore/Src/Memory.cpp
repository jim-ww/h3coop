#include "Memory.h"

#include <Windows.h>

#include <cstring>

namespace {
    __declspec(noinline) void Copy(void* p_To, const void* p_From, size_t p_Size) {
        memcpy(p_To, p_From, p_Size);
    }

    bool GuardedCopy(void* p_To, const void* p_From, size_t p_Size) {
        __try {
            Copy(p_To, p_From, p_Size);
            return true;
        }
        __except (GetExceptionCode() == EXCEPTION_ACCESS_VIOLATION ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH) {
            return false;
        }
    }
}

bool Memory::Call(uintptr_t p_Function, const uintptr_t (&p_Args)[4], uintptr_t& p_Result) {
    using Function_t = uintptr_t(__fastcall*)(uintptr_t, uintptr_t, uintptr_t, uintptr_t);

    __try {
        p_Result = reinterpret_cast<Function_t>(p_Function)(p_Args[0], p_Args[1], p_Args[2], p_Args[3]);
        return true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool Memory::Read(uintptr_t p_Address, void* p_Out, size_t p_Size) {
    return GuardedCopy(p_Out, reinterpret_cast<const void*>(p_Address), p_Size);
}

bool Memory::Write(uintptr_t p_Address, const void* p_Data, size_t p_Size) {
    DWORD s_Protect;
    if (!VirtualProtect(reinterpret_cast<void*>(p_Address), p_Size, PAGE_EXECUTE_READWRITE, &s_Protect)) {
        return false;
    }

    const bool s_Ok = GuardedCopy(reinterpret_cast<void*>(p_Address), p_Data, p_Size);
    VirtualProtect(reinterpret_cast<void*>(p_Address), p_Size, s_Protect, &s_Protect);
    return s_Ok;
}

std::string Memory::ClassName(uintptr_t p_Object) {
    uintptr_t s_Vtable, s_Col;
    uint32_t s_TypeOffset, s_SelfOffset;

    if (!Read(p_Object, s_Vtable) || !Read(s_Vtable - 8, s_Col) ||
        !Read(s_Col + 0x0C, s_TypeOffset) || !Read(s_Col + 0x14, s_SelfOffset)) {
        return {};
    }

    char s_Name[256] = {};
    Read(s_Col - s_SelfOffset + s_TypeOffset + 0x10, s_Name, sizeof(s_Name) - 1);
    return s_Name;
}

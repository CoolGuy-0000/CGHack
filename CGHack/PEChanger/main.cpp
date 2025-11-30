#include <Windows.h>
#include <vector>
#include <iostream>

// Helper struct to manage file handles
struct ScopedHandle {
    HANDLE handle;
    ScopedHandle(HANDLE h) : handle(h) {}
    ~ScopedHandle() {
        if (handle != INVALID_HANDLE_VALUE && handle != nullptr) {
            CloseHandle(handle);
        }
    }
    operator HANDLE() const { return handle; }
};

// Use uintptr_t for pointer arithmetic to be safe and cleaner
typedef void* ADDRESS;

void GetCodeSection(ADDRESS buffer, IMAGE_SECTION_HEADER*& section_header, ADDRESS& section) {
    uintptr_t base = (uintptr_t)buffer;
    IMAGE_DOS_HEADER* dosHeader = (IMAGE_DOS_HEADER*)base;
    IMAGE_NT_HEADERS32* NTHeader = (IMAGE_NT_HEADERS32*)(base + dosHeader->e_lfanew);

    IMAGE_SECTION_HEADER* _section = IMAGE_FIRST_SECTION(NTHeader);

    for (int i = 0; i < NTHeader->FileHeader.NumberOfSections; i++) {
        if (_section->VirtualAddress == NTHeader->OptionalHeader.BaseOfCode) {
            section_header = _section;
            section = (ADDRESS)(base + _section->PointerToRawData);
            return;
        }
        _section++;
    }
    // Should probably handle case where code section is not found
    section_header = nullptr;
    section = nullptr;
}

void SetRelocToNull(ADDRESS buffer) {
    uintptr_t base = (uintptr_t)buffer;
    IMAGE_DOS_HEADER* dosHeader = (IMAGE_DOS_HEADER*)base;
    IMAGE_NT_HEADERS32* NTHeader = (IMAGE_NT_HEADERS32*)(base + dosHeader->e_lfanew);

    // DataDirectory[5] is IMAGE_DIRECTORY_ENTRY_BASERELOC
    NTHeader->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_BASERELOC].VirtualAddress = 0;
    NTHeader->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_BASERELOC].Size = 0;
}

int WINAPI WinMain(HINSTANCE hInstance, HINSTANCE hPrevInstance, LPSTR lpCmdLine, int nCmdShow) {

    ScopedHandle hGameFile(CreateFileA("hl2.exe", GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL));
    if (hGameFile == INVALID_HANDLE_VALUE) {
        MessageBoxA(0, "cannot open hl2.exe!", "ERROR!", MB_OK);
        return -1;
    }

    ScopedHandle hBinFile(CreateFileA("cheat_bin.dll", GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL));
    if (hBinFile == INVALID_HANDLE_VALUE) {
        MessageBoxA(0, "cannot open cheat_bin.dll!", "ERROR!", MB_OK);
        return -1;
    }

    LARGE_INTEGER gameFileSize, binFileSize;
    if (!GetFileSizeEx(hGameFile, &gameFileSize) || !GetFileSizeEx(hBinFile, &binFileSize)) {
        MessageBoxA(0, "Failed to get file sizes!", "ERROR!", MB_OK);
        return -1;
    }

    // Using vector for buffer management. Note that for PE parsing we need contiguous memory.
    // However, if we want to modify and write back, a vector is fine.
    // The original code used VirtualAlloc with PAGE_EXECUTE_READWRITE.
    // PAGE_EXECUTE is not needed for just reading/writing files, unless we were executing code from it (which we aren't here).
    // Standard heap memory is fine.
    std::vector<uint8_t> GameBuffer(gameFileSize.LowPart); // Assuming < 4GB for 32-bit build
    std::vector<uint8_t> BinBuffer(binFileSize.LowPart);

    DWORD bytesRead;
    if (!ReadFile(hGameFile, GameBuffer.data(), (DWORD)GameBuffer.size(), &bytesRead, NULL) || bytesRead != GameBuffer.size()) {
        MessageBoxA(0, "cannot read hl2.exe!", "ERROR!", MB_OK);
        return -1;
    }
    if (!ReadFile(hBinFile, BinBuffer.data(), (DWORD)BinBuffer.size(), &bytesRead, NULL) || bytesRead != BinBuffer.size()) {
        MessageBoxA(0, "cannot read cheat_bin.dll!", "ERROR!", MB_OK);
        return -1;
    }

    IMAGE_DOS_HEADER* GameMZHeader = (IMAGE_DOS_HEADER*)GameBuffer.data();
    IMAGE_DOS_HEADER* BinMZHeader = (IMAGE_DOS_HEADER*)BinBuffer.data();

    if (GameMZHeader->e_magic != IMAGE_DOS_SIGNATURE) {
        MessageBoxA(0, "hl2.exe is not a PE!, What?", "ERROR!", MB_OK);
        return -1;
    }
    if (BinMZHeader->e_magic != IMAGE_DOS_SIGNATURE) {
        MessageBoxA(0, "cheat_bin.dll is not a PE!, What?", "ERROR!", MB_OK);
        return -1;
    }

    IMAGE_NT_HEADERS32* GameNTHeader = (IMAGE_NT_HEADERS32*)(GameBuffer.data() + GameMZHeader->e_lfanew);
    // Unused: IMAGE_NT_HEADERS32* BinNTHeader = (IMAGE_NT_HEADERS32*)(BinBuffer.data() + BinMZHeader->e_lfanew);

    SetRelocToNull(GameBuffer.data());

    IMAGE_SECTION_HEADER* GameCodeSectionHeader = nullptr;
    IMAGE_SECTION_HEADER* BinCodeSectionHeader = nullptr;
    ADDRESS GameCodeSection = nullptr;
    ADDRESS BinCodeSection = nullptr;

    GetCodeSection(GameBuffer.data(), GameCodeSectionHeader, GameCodeSection);
    GetCodeSection(BinBuffer.data(), BinCodeSectionHeader, BinCodeSection);

    if (!GameCodeSectionHeader || !BinCodeSectionHeader) {
        MessageBoxA(0, "Failed to find code sections!", "ERROR!", MB_OK);
        return -1;
    }

    GameNTHeader->OptionalHeader.AddressOfEntryPoint = GameCodeSectionHeader->VirtualAddress;
    GameCodeSectionHeader->Characteristics |= BinCodeSectionHeader->Characteristics;

    // The original code had: *(DWORD*)((DWORD)BinCodeSection + 2)
    // This expects the first instruction to be something like a JMP or CALL followed by a size,
    // or specifically formatted data.
    // Looking at cheat_bin.ASM:
    // jmp GL001
    // DD code_size
    // GL001:
    // JMP is EB xx or E9 xx xx xx xx.
    // 'jmp GL001' (short jump) is 2 bytes.
    // So +2 points to 'DD code_size'.
    // We should probably verify this or at least document it.
    DWORD copySize = *(DWORD*)((uintptr_t)BinCodeSection + 2);

    // Safety check to ensure we don't overflow the GameCodeSection
    // SizeOfRawData is aligned, VirtualSize is actual.
    if (copySize > GameCodeSectionHeader->SizeOfRawData) {
         MessageBoxA(0, "Injected code is too large for target section!", "ERROR!", MB_OK);
         return -1;
    }

    memcpy(GameCodeSection, BinCodeSection, copySize);

    SetFilePointer(hGameFile, 0, NULL, FILE_BEGIN);
    DWORD bytesWritten;
    if (!WriteFile(hGameFile, GameBuffer.data(), (DWORD)GameBuffer.size(), &bytesWritten, NULL) || bytesWritten != GameBuffer.size()) {
        MessageBoxA(0, "Failed to write hl2.exe!", "ERROR!", MB_OK);
        return -1;
    }

    MessageBoxA(0, "Success to write PE on hl2.exe!", "Success!", MB_OK);

    // Handles closed by ScopedHandle destructor
    return 0;
}

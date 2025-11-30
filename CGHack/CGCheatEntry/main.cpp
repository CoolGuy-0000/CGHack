#include <Windows.h>
#include <stdio.h>
#include <vector>
#include <algorithm>
#include <string>

typedef int (*LauncherMain_t)(HINSTANCE hInstance, HINSTANCE hPrevInstance, LPSTR lpCmdLine, int nCmdShow);

typedef struct _PEB_LDR_DATA {
	UINT8 _PADDING_[12];
	LIST_ENTRY InLoadOrderModuleList;
	LIST_ENTRY InMemoryOrderModuleList;
	LIST_ENTRY InInitializationOrderModuleList;
} PEB_LDR_DATA, * PPEB_LDR_DATA;

typedef struct _PEB {
#ifdef _WIN64
	UINT8 _PADDING_[24];
#else
	UINT8 _PADDING_[12];
#endif
	PEB_LDR_DATA* Ldr;
} PEB, * PPEB;

typedef struct _LDR_DATA_TABLE_ENTRY {
	LIST_ENTRY InLoadOrderLinks;
	LIST_ENTRY InMemoryOrderLinks;
	LIST_ENTRY InInitializationOrderLinks;
	VOID* DllBase;
} LDR_DATA_TABLE_ENTRY, * PLDR_DATA_TABLE_ENTRY;

typedef struct _UNLINKED_MODULE
{
	HMODULE hModule;
	PLIST_ENTRY RealInLoadOrderLinks;
	PLIST_ENTRY RealInMemoryOrderLinks;
	PLIST_ENTRY RealInInitializationOrderLinks;
	PLDR_DATA_TABLE_ENTRY Entry;
} UNLINKED_MODULE;

#define UNLINK(x)					\
	(x).Flink->Blink = (x).Blink;	\
	(x).Blink->Flink = (x).Flink;

std::vector<UNLINKED_MODULE> UnlinkedModules;

struct FindModuleHandle
{
	HMODULE m_hModule;
	FindModuleHandle(HMODULE hModule) : m_hModule(hModule)
	{
	}
	bool operator() (UNLINKED_MODULE const& Module) const
	{
		return (Module.hModule == m_hModule);
	}
};

void UnlinkModuleFromPEB(HMODULE hModule)
{
	std::vector<UNLINKED_MODULE>::iterator it = std::find_if(UnlinkedModules.begin(), UnlinkedModules.end(), FindModuleHandle(hModule));
	if (it != UnlinkedModules.end())
	{
		return;
	}

#ifdef _WIN64
	PPEB pPEB = (PPEB)__readgsqword(0x60);
#else
	PPEB pPEB = (PPEB)__readfsdword(0x30);
#endif

	PLIST_ENTRY CurrentEntry = pPEB->Ldr->InLoadOrderModuleList.Flink;
	PLDR_DATA_TABLE_ENTRY Current = nullptr;

	while (CurrentEntry != &pPEB->Ldr->InLoadOrderModuleList && CurrentEntry != nullptr)
	{
		Current = CONTAINING_RECORD(CurrentEntry, LDR_DATA_TABLE_ENTRY, InLoadOrderLinks);
		if (Current->DllBase == hModule)
		{
			UNLINKED_MODULE CurrentModule = { 0 };
			CurrentModule.hModule = hModule;
			CurrentModule.RealInLoadOrderLinks = Current->InLoadOrderLinks.Blink->Flink;
			CurrentModule.RealInInitializationOrderLinks = Current->InInitializationOrderLinks.Blink->Flink;
			CurrentModule.RealInMemoryOrderLinks = Current->InMemoryOrderLinks.Blink->Flink;
			CurrentModule.Entry = Current;
			UnlinkedModules.push_back(CurrentModule);

			UNLINK(Current->InLoadOrderLinks);
			UNLINK(Current->InInitializationOrderLinks);
			UNLINK(Current->InMemoryOrderLinks);

			break;
		}

		CurrentEntry = CurrentEntry->Flink;
	}
}

static std::string GetBaseDir(const std::string& path)
{
	std::string basedir = path;
	size_t lastSlash = basedir.find_last_of("\\/");
	if (lastSlash != std::string::npos)
	{
		basedir = basedir.substr(0, lastSlash);
	}
	return basedir;
}

DWORD WINAPI LauncherMain(HMODULE module) {
	HMODULE Game = GetModuleHandleA("hl2.exe");
	if (!Game) {
		// Fallback if not injected into hl2.exe, though unlikely given the context
		MessageBoxA(0, "Could not get handle to hl2.exe", "Launcher Error", MB_OK);
		return 0;
	}

	char moduleName[MAX_PATH];
	if (!GetModuleFileNameA(Game, moduleName, MAX_PATH))
	{
		MessageBoxA(0, "Failed calling GetModuleFileName", "Launcher Error", MB_OK);
		return 0;
	}

	std::string pRootDir = GetBaseDir(moduleName);

	char* pEnvPath = getenv("PATH");
	std::string envPathStr = pEnvPath ? pEnvPath : "";
	std::string newPath = "PATH=" + pRootDir + "\\bin\\;" + envPathStr;

	// _putenv expects a mutable buffer that stays around, but MSVC _putenv copies it.
	// To be safe and compliant with potential different CRT implementations, we usually just pass a string.
	// However, if we want to be strictly correct with POSIX putenv, we might need a static buffer or leak it.
	// _putenv in MSVC CRT creates a copy of the string, so using a local std::string's c_str() is fine *if* it's immediately used.
	// But wait, the environment variable is set for the process.
	// MSVC docs: "_putenv makes a copy of the string." -> Safe to pass .c_str() of a temporary/local string?
	// Actually, let's just do it.
	_putenv(newPath.c_str());

	std::string launcherPath = pRootDir + "\\bin\\launcher.dll";

	HINSTANCE launcher = LoadLibraryExA(launcherPath.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);

	if (!launcher) {
		MessageBoxA(0, "Cannot Run!", "Launcher Error", MB_OK);
		return 0;
	}

	LauncherMain_t main = (LauncherMain_t)GetProcAddress(launcher, "LauncherMain");
	if (!main) {
		MessageBoxA(0, "Could not find LauncherMain!", "Launcher Error", MB_OK);
		return 0;
	}

	STARTUPINFOA si;
	GetStartupInfoA(&si);
	return main(Game, nullptr, GetCommandLineA(), si.wShowWindow);
}

DWORD WINAPI ThreadCheatLoader(HMODULE module) {
	HMODULE final_dll = nullptr;
	while (final_dll == nullptr) {
		final_dll = GetModuleHandleA("TextShaping.dll");
		Sleep(100);
	}

	HMODULE cheat_dll = LoadLibraryA("cheat.dll");
	if (cheat_dll) UnlinkModuleFromPEB(cheat_dll);

	FreeLibraryAndExitThread(module, 0);
	return 0;
}

BOOL WINAPI DllMain(HINSTANCE hinstDLL, DWORD fdwReason, LPVOID lpvReserved) {

	if (fdwReason == DLL_PROCESS_ATTACH) {
		HANDLE MainThread = CreateThread(nullptr, 0x1000, (LPTHREAD_START_ROUTINE)LauncherMain, hinstDLL, 0, nullptr);
		if(MainThread) {
			SetThreadPriority(MainThread, THREAD_PRIORITY_HIGHEST);
			CloseHandle(MainThread); // Good practice to close thread handles if not needed
		}

		HANDLE CheatThread = CreateThread(nullptr, 0x1000, (LPTHREAD_START_ROUTINE)ThreadCheatLoader, hinstDLL, 0, nullptr);
		if (CheatThread) {
			CloseHandle(CheatThread);
		}
	}

	return TRUE;
}

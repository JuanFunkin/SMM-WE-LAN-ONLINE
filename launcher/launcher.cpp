// Crea una copia del juego, le anade Aurie y la abre. El exe original no se toca.
#include <windows.h>
#include <string>

static int Fail(const wchar_t* message)
{
	MessageBoxW(nullptr, message, L"SMMWE Online", MB_ICONERROR);
	return 1;
}

static bool Exists(const std::wstring& path)
{
	return GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES;
}

static bool Run(std::wstring command, const std::wstring& folder, bool wait)
{
	STARTUPINFOW si{ sizeof(si) };
	PROCESS_INFORMATION pi{};
	if (!CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE,
		wait ? CREATE_NO_WINDOW : 0, nullptr, folder.c_str(), &si, &pi))
		return false;
	DWORD code = 0;
	if (wait)
	{
		WaitForSingleObject(pi.hProcess, INFINITE);
		GetExitCodeProcess(pi.hProcess, &code);
	}
	CloseHandle(pi.hThread);
	CloseHandle(pi.hProcess);
	return code == 0;
}

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int)
{
	wchar_t self[MAX_PATH];
	GetModuleFileNameW(nullptr, self, MAX_PATH);
	std::wstring folder(self);
	folder.erase(folder.find_last_of(L'\\'));

	std::wstring game = folder + L"\\SMM_WE.exe";
	std::wstring copy = folder + L"\\SMM_WE_online.exe";
	std::wstring patcher = folder + L"\\online_tools\\AuriePatcher.exe";
	std::wstring core = folder + L"\\online_tools\\AurieCore.dll";

	if (!Exists(game)) return Fail(L"Pon este launcher junto a SMM_WE.exe");
	if (!Exists(patcher) || !Exists(core)) return Fail(L"Falta la carpeta online_tools");
	if (!CopyFileW(game.c_str(), copy.c_str(), FALSE))
		return Fail(L"No se pudo copiar el juego. Cierralo si ya esta abierto.");

	std::wstring patch = L"\"" + patcher + L"\" \"" + copy + L"\" \"" + core + L"\" install";
	if (!Run(patch, folder, true)) return Fail(L"AuriePatcher fallo. Revisa el antivirus.");
	if (!Run(L"\"" + copy + L"\"", folder, false)) return Fail(L"No se pudo abrir el juego.");
	return 0;
}

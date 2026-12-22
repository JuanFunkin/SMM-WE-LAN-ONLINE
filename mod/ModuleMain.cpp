// SMMWE Online - fase 1: texto en pantalla y volcado de variables
// Dear ImGui se compila dentro de este mismo archivo (la carpeta la copia el workflow)
#include "imgui/imgui.cpp"
#include "imgui/imgui_draw.cpp"
#include "imgui/imgui_tables.cpp"
#include "imgui/imgui_widgets.cpp"
#include "imgui/imgui_impl_dx11.cpp"
#pragma comment(lib, "d3d11.lib")
#include <YYToolkit/YYTK_Shared.hpp>
#include <windows.h>
#include <fstream>
#include <string>
using namespace Aurie;
using namespace YYTK;

static YYTKInterface* g_yytk = nullptr;

static std::string g_room = "?";
static std::string g_status = "F9 datos | F10 guardar nivel | F11 abrir nivel guardado";

static void Draw(IDXGISwapChain* swap)
{
	static ID3D11Device* device = nullptr;
	static ID3D11DeviceContext* context = nullptr;
	if (!device)
	{
		if (FAILED(swap->GetDevice(__uuidof(ID3D11Device), reinterpret_cast<void**>(&device))))
			return;
		device->GetImmediateContext(&context);
		ImGui::CreateContext();
		ImGui::GetIO().IniFilename = nullptr;
		ImGui_ImplDX11_Init(device, context);
	}

	ID3D11Texture2D* buffer = nullptr;
	if (FAILED(swap->GetBuffer(0, __uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&buffer))))
		return;
	D3D11_TEXTURE2D_DESC desc{};
	buffer->GetDesc(&desc);
	ID3D11RenderTargetView* target = nullptr;
	HRESULT result = device->CreateRenderTargetView(buffer, nullptr, &target);
	buffer->Release();
	if (FAILED(result))
		return;

	ImGui::GetIO().DisplaySize = ImVec2((float)desc.Width, (float)desc.Height);
	ImGui_ImplDX11_NewFrame();
	ImGui::NewFrame();
	std::string text = "SMMWE Online cargado\nSala: " + g_room + "\n" + g_status;
	ImDrawList* list = ImGui::GetForegroundDrawList();
	ImVec2 size = ImGui::CalcTextSize(text.c_str());
	list->AddRectFilled(ImVec2(8, 8), ImVec2(24 + size.x, 24 + size.y), IM_COL32(0, 0, 0, 190), 4.0f);
	list->AddText(ImVec2(16, 16), IM_COL32(255, 230, 0, 255), text.c_str());
	ImGui::Render();

	ID3D11RenderTargetView* oldTarget = nullptr;
	ID3D11DepthStencilView* oldDepth = nullptr;
	context->OMGetRenderTargets(1, &oldTarget, &oldDepth);
	context->OMSetRenderTargets(1, &target, nullptr);
	ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
	context->OMSetRenderTargets(1, &oldTarget, oldDepth);
	if (oldTarget) oldTarget->Release();
	if (oldDepth) oldDepth->Release();
	target->Release();
}

static void Log(const std::string& text)
{
	std::ofstream file("smmwe_online_log.txt", std::ios::app);
	file << text << "\n";
}

static RValue Call(const char* name, std::vector<RValue> args)
{
	return g_yytk->CallBuiltin(name, args);
}

static std::string Text(const RValue& value)
{
	return Call("string", { value }).ToString();
}

static std::string RoomName()
{
	CInstance* global = nullptr;
	RValue room;
	if (!AurieSuccess(g_yytk->GetGlobalInstance(&global)) ||
		!AurieSuccess(g_yytk->GetBuiltin("room", global, 0, room)))
		return "?";
	return Call("room_get_name", { room }).ToString();
}

static bool Secret(const std::string& name)
{
	for (const char* word : { "token", "pass", "secret", "auth" })
		if (name.find(word) != std::string::npos)
			return true;
	return false;
}

static void DumpGlobals()
{
	RValue id(-5); // la constante "global" de GameMaker
	RValue names = Call("variable_instance_get_names", { id });
	int total = Call("array_length", { names }).ToInt32();
	Log("== GLOBALES : " + std::to_string(total));
	for (int i = 0; i < total; i++)
	{
		RValue name = Call("array_get", { names, RValue(i) });
		std::string key = name.ToString();
		if (Secret(key))
			continue;
		std::string value = Text(Call("variable_instance_get", { id, name }));
		if (value.size() > 200)
			value = value.substr(0, 200) + "...";
		Log("  " + key + " = " + value);
	}
}

// ---- Prueba de nivel compartido: F10 guarda el nivel actual, F11 lo abre ----
static const char* kLevelKeys[] = { "level_id", "nm_id", "level_name", "desc", "nm_play", "intentos",
	"number_like", "tag1_pub", "tag2_pub", "nrecord", "record", "style_course" };

static std::string Escape(const std::string& in)
{
	std::string out;
	for (char c : in)
	{
		if (c == '\\') out += "\\\\";
		else if (c == '\n') out += "\\n";
		else if (c == '\r') out += "\\r";
		else if (c == '\t') out += "\\t";
		else out += c;
	}
	return out;
}

static std::string Unescape(const std::string& in)
{
	std::string out;
	for (size_t i = 0; i < in.size(); i++)
	{
		if (in[i] == '\\' && i + 1 < in.size())
		{
			char n = in[++i];
			out += (n == 'n') ? '\n' : (n == 'r') ? '\r' : (n == 't') ? '\t' : n;
		}
		else out += in[i];
	}
	return out;
}

static std::string SaveLevel()
{
	std::string id = Text(Call("variable_global_get", { RValue("level_id") }));
	if (id.empty() || id == "0")
		return "No hay nivel cargado (entra a uno primero)";
	std::ofstream file("smmwe_level_snapshot.txt", std::ios::trunc | std::ios::binary);
	size_t playSize = 0;
	for (const char* key : kLevelKeys)
	{
		RValue value = Call("variable_global_get", { RValue(key) });
		bool isText = Call("is_string", { value }).ToBoolean();
		std::string text = isText ? value.ToString() : Text(value);
		if (std::string(key) == "nm_play")
			playSize = text.size();
		file << key << "\t" << (isText ? "s" : "n") << "\t" << Escape(text) << "\n";
	}
	return "Nivel " + id + " guardado (nm_play: " + std::to_string(playSize) + " car.)";
}

static std::string LoadLevel()
{
	std::ifstream file("smmwe_level_snapshot.txt", std::ios::binary);
	if (!file)
		return "No hay smmwe_level_snapshot.txt (usa F10 antes)";
	std::string line;
	int count = 0;
	while (std::getline(file, line))
	{
		size_t a = line.find('\t'), b = line.find('\t', a + 1);
		if (a == std::string::npos || b == std::string::npos)
			continue;
		std::string key = line.substr(0, a), kind = line.substr(a + 1, b - a - 1);
		std::string text = Unescape(line.substr(b + 1));
		RValue value = (kind == "s") ? RValue(std::string_view(text)) : RValue(atof(text.c_str()));
		Call("variable_global_set", { RValue(key), value });
		count++;
	}
	RValue room = Call("asset_get_index", { RValue("rm_guardabot_play") });
	Call("room_goto", { room });
	return "Nivel cargado (" + std::to_string(count) + " variables), entrando a la sala";
}

static void Dump(const char* objectName)
{
	RValue object = Call("asset_get_index", { RValue(objectName) });
	int count = Call("instance_number", { object }).ToInt32();
	Log(std::string("== ") + objectName + " : " + std::to_string(count) + " instancia(s)");
	if (count < 1)
		return;

	RValue id = Call("instance_find", { object, RValue(0) });
	for (const char* builtin : { "x", "y", "sprite_index", "image_index", "image_xscale" })
		Log(std::string("  ") + builtin + " = " + Text(Call("variable_instance_get", { id, RValue(builtin) })));

	RValue names = Call("variable_instance_get_names", { id });
	int total = Call("array_length", { names }).ToInt32();
	for (int i = 0; i < total; i++)
	{
		RValue name = Call("array_get", { names, RValue(i) });
		if (Secret(name.ToString()))
			continue;
		std::string value = Text(Call("variable_instance_get", { id, name }));
		if (value.size() > 200)
			value = value.substr(0, 200) + "...";
		Log("  " + name.ToString() + " = " + value);
	}
}

static void OnFrame(IDXGISwapChain* swap)
{
	// Se dibuja primero: asi el texto aparece aunque falle la lectura del juego
	Draw(swap);
	static std::string lastRoom;
	static bool wasDown = false, wasF10 = false, wasF11 = false;
	static unsigned frame = 0;
	try
	{
		if (++frame % 30 == 0)
		{
			std::string room = RoomName();
			if (room != lastRoom)
			{
				lastRoom = room;
				g_room = room;
				Log("Sala: " + room);
			}
		}

		bool down = (GetAsyncKeyState(VK_F9) & 0x8000) != 0;
		if (down && !wasDown)
		{
			Log("---- F9 en " + RoomName() + " ----");
			DumpGlobals();
			for (const char* name : { "obj_mario", "obj_nivelesmundiales", "obj_nm_control",
				"obj_levelmanager", "obj_load_level", "obj_persistent", "obj_DSM_control" })
				Dump(name);
			Log("---- fin ----");
			g_status = "Datos guardados en smmwe_online_log.txt";
		}
		wasDown = down;

		bool f10 = (GetAsyncKeyState(VK_F10) & 0x8000) != 0;
		if (f10 && !wasF10)
		{
			g_status = SaveLevel();
			Log(g_status);
		}
		wasF10 = f10;

		bool f11 = (GetAsyncKeyState(VK_F11) & 0x8000) != 0;
		if (f11 && !wasF11)
		{
			g_status = LoadLevel();
			Log(g_status);
		}
		wasF11 = f11;
	}
	catch (...)
	{
		g_status = "Error al leer el juego";
		Log(g_status);
	}
}

// YYToolkit 5 no engancha Present por si solo, asi que lo hacemos aqui
using PresentFn = HRESULT(WINAPI*)(IDXGISwapChain*, UINT, UINT);
static PresentFn g_present = nullptr;

static HRESULT WINAPI HookPresent(IDXGISwapChain* swap, UINT sync, UINT flags)
{
	if (!g_present)
		return S_OK;
	OnFrame(swap);
	return g_present(swap, sync, flags);
}

// Crea un swap chain temporal solo para saber donde esta la funcion Present
static void* FindPresent()
{
	HWND window = CreateWindowExW(0, L"STATIC", L"", WS_OVERLAPPED, 0, 0, 8, 8, nullptr, nullptr, nullptr, nullptr);
	if (!window)
		return nullptr;
	DXGI_SWAP_CHAIN_DESC desc{};
	desc.BufferCount = 1;
	desc.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
	desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
	desc.OutputWindow = window;
	desc.SampleDesc.Count = 1;
	desc.Windowed = TRUE;
	IDXGISwapChain* swap = nullptr;
	ID3D11Device* device = nullptr;
	void* present = nullptr;
	if (SUCCEEDED(D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0,
		D3D11_SDK_VERSION, &desc, &swap, &device, nullptr, nullptr)))
	{
		present = (*reinterpret_cast<void***>(swap))[8];
		swap->Release();
		device->Release();
	}
	DestroyWindow(window);
	return present;
}

EXPORTED AurieStatus ModuleInitialize(IN AurieModule* Module, IN const fs::path& ModulePath)
{
	UNREFERENCED_PARAMETER(ModulePath);
	g_yytk = YYTK::GetInterface();
	if (!g_yytk)
		return AURIE_MODULE_DEPENDENCY_NOT_RESOLVED;
	Log("Mod cargado");

	void* present = FindPresent();
	if (!present)
	{
		Log("No se encontro Present");
		return AURIE_MODULE_INITIALIZATION_FAILED;
	}
	AurieStatus status = MmCreateHook(Module, "SMMWE_Present", present,
		reinterpret_cast<PVOID>(HookPresent), reinterpret_cast<PVOID*>(&g_present));
	Log(std::string("Enganche de Present: ") + AurieStatusToString(status));
	return status;
}

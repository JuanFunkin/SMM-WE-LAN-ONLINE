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
static std::string g_status = "Pulsa F9 para guardar datos";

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
	static bool wasDown = false;
	static unsigned frame = 0;
	static int pendingGlobals = 0;
	try
	{
		if (pendingGlobals > 0 && --pendingGlobals == 0)
		{
			Log("---- globales automaticas en " + RoomName() + " ----");
			DumpGlobals();
		}
		if (++frame % 30 == 0)
		{
			std::string room = RoomName();
			if (room != lastRoom)
			{
				lastRoom = room;
				g_room = room;
				if (room == "rm_guardabot_play" || room == "rm_DSM" || room == "rm_course_world")
					pendingGlobals = 120;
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

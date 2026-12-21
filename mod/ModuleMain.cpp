// SMMWE Online - fase 1: prueba de carga y volcado de variables
#include <YYToolkit/YYTK_Shared.hpp>
#include <windows.h>
#include <fstream>
#include <string>
using namespace Aurie;
using namespace YYTK;

static YYTKInterface* g_yytk = nullptr;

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
		std::string value = Text(Call("variable_instance_get", { id, name }));
		if (value.size() > 200)
			value = value.substr(0, 200) + "...";
		Log("  " + name.ToString() + " = " + value);
	}
}

static void FrameCallback(FWFrame& context)
{
	UNREFERENCED_PARAMETER(context);
	static std::string lastRoom;
	static bool wasDown = false;
	static unsigned frame = 0;
	try
	{
		if (++frame % 30 == 0)
		{
			std::string room = RoomName();
			if (room != lastRoom)
			{
				lastRoom = room;
				Log("Sala: " + room);
			}
		}

		bool down = (GetAsyncKeyState(VK_F9) & 0x8000) != 0;
		if (down && !wasDown)
		{
			Log("---- F9 en " + RoomName() + " ----");
			for (const char* name : { "obj_mario", "obj_nivelesmundiales", "obj_nm_control",
				"obj_levelmanager", "obj_load_level", "obj_persistent", "obj_DSM_control" })
				Dump(name);
			Log("---- fin ----");
			Beep(1000, 150);
		}
		wasDown = down;
	}
	catch (...)
	{
		Log("Error al leer el juego");
	}
}

EXPORTED AurieStatus ModuleInitialize(IN AurieModule* Module, IN const fs::path& ModulePath)
{
	UNREFERENCED_PARAMETER(ModulePath);
	g_yytk = YYTK::GetInterface();
	if (!g_yytk)
		return AURIE_MODULE_DEPENDENCY_NOT_RESOLVED;
	Log("Mod cargado");
	return g_yytk->CreateCallback(Module, EVENT_FRAME, FrameCallback, 0);
}

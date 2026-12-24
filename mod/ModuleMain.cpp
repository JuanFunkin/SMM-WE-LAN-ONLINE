// SMMWE Online - fase 2: menu LAN, chat, nivel compartido y jugadores fantasma
// Dear ImGui se compila dentro de este mismo archivo (la carpeta la copia el workflow)
#define NOMINMAX
#include <winsock2.h>
#include <ws2tcpip.h>
#include "imgui/imgui.cpp"
#include "imgui/imgui_draw.cpp"
#include "imgui/imgui_tables.cpp"
#include "imgui/imgui_widgets.cpp"
#include "imgui/imgui_impl_dx11.cpp"
#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "ws2_32.lib")
#include <YYToolkit/YYTK_Shared.hpp>
#include <windows.h>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>
#include <map>
#include <deque>
#include <set>
#include <mutex>
#include <thread>
#include <atomic>
#include <memory>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
using namespace Aurie;
using namespace YYTK;

static YYTKInterface* g_yytk = nullptr;

static std::string g_room = "?";
static bool IsPlayRoom();
static std::string g_status = "F7 abre el menu online";
static float g_bw = 1152.0f, g_bh = 648.0f; // tamano del buffer de pantalla del juego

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

static std::vector<std::string> Split(const std::string& text, char sep)
{
	std::vector<std::string> parts;
	std::string part;
	std::istringstream stream(text);
	while (std::getline(stream, part, sep))
		parts.push_back(part);
	return parts;
}

static std::string Num(double value)
{
	char buffer[64];
	snprintf(buffer, sizeof(buffer), "%.2f", value);
	return buffer;
}

static std::string Clean(std::string text, size_t maxLength)
{
	for (char& c : text)
		if (c == '\t' || c == '\n' || c == '\r' || (unsigned char)c < 32)
			c = ' ';
	if (text.size() > maxLength)
		text.resize(maxLength);
	return text;
}

// ======================= RED (TCP con Winsock) =======================

enum MsgType : uint8_t
{
	MSG_HELLO = 1,    // cliente -> anfitrion: nombre
	MSG_WELCOME = 2,  // anfitrion -> cliente: su id
	MSG_PLAYERS = 3,  // anfitrion -> todos: lista de jugadores
	MSG_CHAT = 4,     // chat
	MSG_LEVEL = 5,    // anfitrion -> clientes: nivel a abrir
	MSG_POS = 6,      // posicion de Mario
	MSG_BYE = 7,      // alguien se desconecto (generado en local)
	MSG_CONFIG = 8,   // anfitrion -> clientes: ajustes de la sala
	MSG_SUBMIT = 9,   // cliente -> anfitrion: "elegi este nivel" (si esta permitido)
	MSG_STATUS = 10,  // nivel en el que esta cada jugador
	MSG_REQUEST = 11, // pedir el nivel de otro jugador (boton Ir)
	MSG_LEVELDATA = 12, // respuesta con el nivel pedido
	MSG_RACE = 13,    // modo carrera: "go" (empezar cuenta atras) y "banner" (ganador)
	MSG_READY = 14,   // cliente -> anfitrion: nivel cargado, listo para la carrera
	MSG_FINISH = 15,  // cliente -> anfitrion: llegue a la meta (tiempo en ms)
	MSG_INFO = 100,   // texto de estado (local)
	MSG_FAIL = 101    // fallo de conexion (local)
};

struct Peer
{
	SOCKET sock = INVALID_SOCKET;
	int id = 0;
	std::string in, out;
};

struct Inbound
{
	int from = 0;
	uint8_t type = 0;
	std::string data;
};

static std::mutex g_netMx;
static std::vector<std::unique_ptr<Peer>> g_peers;
static std::deque<Inbound> g_inbox;
static SOCKET g_listen = INVALID_SOCKET;
static std::atomic<bool> g_netRun{ false };
static std::thread* g_netThread = nullptr;
static int g_nextId = 1;

static int g_role = 0;   // 0 nada, 1 anfitrion, 2 cliente
static int g_myId = 0;
static std::string g_myName = "Jugador";
static std::map<int, std::string> g_players;
static std::string g_lastLevel;
static bool g_collision = false; // colision entre jugadores (la decide el anfitrion)
static bool g_anyPick = false;   // si es true, cualquiera puede elegir el nivel de todos
static bool g_raceMode = false;  // modo carrera (lo decide el anfitrion)
enum RacePhase { RACE_NONE = 0, RACE_WAITING = 1, RACE_COUNTDOWN = 2, RACE_RUNNING = 3, RACE_DONE = 4 };
static int g_racePhase = RACE_NONE;
static bool g_raceLoading = false, g_raceFinished = false, g_spawnSet = false;
static ULONGLONG g_raceWaitStart = 0, g_raceGoAt = 0, g_raceStartedAt = 0, g_raceGoFlashUntil = 0, g_raceBannerUntil = 0;
static int g_raceBaseline = 0, g_raceFinalMs = 0;
static double g_spawnX = 0, g_spawnY = 0;
static std::set<int> g_raceReady;     // anfitrion: quien ya cargo el nivel
static std::vector<int> g_raceOrder;  // anfitrion: orden de llegada
static std::string g_raceBanner;
struct PlayerLevel { std::string id, name; };
static std::map<int, PlayerLevel> g_playerLevel; // nivel actual de cada jugador
static ULONGLONG g_suppressUntil = 0;            // evita reenviar un nivel que acabamos de recibir
static const size_t kMaxPlayers = 8;

static void Put32(std::string& s, uint32_t v)
{
	for (int i = 0; i < 4; i++)
		s.push_back((char)((v >> (8 * i)) & 0xFF));
}

static uint32_t Get32(const char* p)
{
	return (uint32_t)(uint8_t)p[0] | ((uint32_t)(uint8_t)p[1] << 8) |
		((uint32_t)(uint8_t)p[2] << 16) | ((uint32_t)(uint8_t)p[3] << 24);
}

static void QueueFrame(Peer& peer, uint8_t type, const std::string& data)
{
	Put32(peer.out, (uint32_t)data.size() + 1);
	peer.out.push_back((char)type);
	peer.out += data;
}

static void SendTo(int id, uint8_t type, const std::string& data)
{
	std::lock_guard<std::mutex> lock(g_netMx);
	for (auto& peer : g_peers)
		if (peer->id == id)
			QueueFrame(*peer, type, data);
}

static void Broadcast(uint8_t type, const std::string& data, int except = -1)
{
	std::lock_guard<std::mutex> lock(g_netMx);
	for (auto& peer : g_peers)
		if (peer->id != except)
			QueueFrame(*peer, type, data);
}

// Estas dos se llaman con g_netMx ya tomado, desde el hilo de red
static void PushInbox(int from, uint8_t type, std::string data)
{
	g_inbox.push_back(Inbound{ from, type, std::move(data) });
}

static void PushLocal(uint8_t type, const std::string& text)
{
	std::lock_guard<std::mutex> lock(g_netMx);
	PushInbox(-1, type, text);
}

static void SetNonBlocking(SOCKET s)
{
	u_long mode = 1;
	ioctlsocket(s, FIONBIO, &mode);
}

static void NetLoop()
{
	std::vector<char> buffer(65536);
	while (g_netRun)
	{
		fd_set readSet, writeSet;
		FD_ZERO(&readSet);
		FD_ZERO(&writeSet);
		bool any = false;
		{
			std::lock_guard<std::mutex> lock(g_netMx);
			if (g_listen != INVALID_SOCKET)
			{
				FD_SET(g_listen, &readSet);
				any = true;
			}
			for (auto& peer : g_peers)
			{
				FD_SET(peer->sock, &readSet);
				if (!peer->out.empty())
					FD_SET(peer->sock, &writeSet);
				any = true;
			}
		}
		if (!any)
		{
			Sleep(10);
			continue;
		}
		timeval timeout{ 0, 10000 };
		select(0, &readSet, &writeSet, nullptr, &timeout);

		std::lock_guard<std::mutex> lock(g_netMx);
		if (g_listen != INVALID_SOCKET && FD_ISSET(g_listen, &readSet))
		{
			SOCKET client = accept(g_listen, nullptr, nullptr);
			if (client != INVALID_SOCKET)
			{
				if (g_peers.size() >= kMaxPlayers - 1)
					closesocket(client);
				else
				{
					SetNonBlocking(client);
					BOOL nodelay = TRUE;
					setsockopt(client, IPPROTO_TCP, TCP_NODELAY, (const char*)&nodelay, sizeof(nodelay));
					auto peer = std::make_unique<Peer>();
					peer->sock = client;
					peer->id = g_nextId++;
					g_peers.push_back(std::move(peer));
				}
			}
		}

		for (size_t i = 0; i < g_peers.size();)
		{
			Peer& peer = *g_peers[i];
			bool dead = false;
			if (FD_ISSET(peer.sock, &readSet))
			{
				int got = recv(peer.sock, buffer.data(), (int)buffer.size(), 0);
				if (got > 0)
					peer.in.append(buffer.data(), got);
				else if (got == 0 || WSAGetLastError() != WSAEWOULDBLOCK)
					dead = true;
				while (!dead && peer.in.size() >= 5)
				{
					uint32_t length = Get32(peer.in.data());
					if (length == 0 || length > 64u * 1024u * 1024u)
					{
						dead = true;
						break;
					}
					if (peer.in.size() < 4 + (size_t)length)
						break;
					uint8_t type = (uint8_t)peer.in[4];
					PushInbox(peer.id, type, peer.in.substr(5, length - 1));
					peer.in.erase(0, 4 + (size_t)length);
				}
			}
			if (!dead && FD_ISSET(peer.sock, &writeSet) && !peer.out.empty())
			{
				int chunk = (int)(peer.out.size() < 65536 ? peer.out.size() : 65536);
				int sent = send(peer.sock, peer.out.data(), chunk, 0);
				if (sent > 0)
					peer.out.erase(0, sent);
				else if (WSAGetLastError() != WSAEWOULDBLOCK)
					dead = true;
			}
			if (dead)
			{
				PushInbox(peer.id, MSG_BYE, "");
				closesocket(peer.sock);
				g_peers.erase(g_peers.begin() + i);
			}
			else
				i++;
		}
	}
}

static void ClientThread(std::string ip, int port, std::string name)
{
	addrinfo hints{};
	addrinfo* result = nullptr;
	hints.ai_family = AF_INET;
	hints.ai_socktype = SOCK_STREAM;
	if (getaddrinfo(ip.c_str(), std::to_string(port).c_str(), &hints, &result) != 0 || !result)
	{
		PushLocal(MSG_FAIL, "IP no valida");
		return;
	}
	SOCKET sock = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
	SetNonBlocking(sock);
	int status = connect(sock, result->ai_addr, (int)result->ai_addrlen);
	freeaddrinfo(result);
	bool connected = (status == 0);
	if (!connected && WSAGetLastError() == WSAEWOULDBLOCK)
	{
		for (int i = 0; i < 100 && g_netRun; i++)
		{
			fd_set writeSet, errorSet;
			FD_ZERO(&writeSet);
			FD_ZERO(&errorSet);
			FD_SET(sock, &writeSet);
			FD_SET(sock, &errorSet);
			timeval timeout{ 0, 100000 };
			if (select(0, nullptr, &writeSet, &errorSet, &timeout) > 0)
			{
				connected = FD_ISSET(sock, &writeSet) && !FD_ISSET(sock, &errorSet);
				break;
			}
		}
	}
	if (!connected)
	{
		closesocket(sock);
		if (g_netRun)
			PushLocal(MSG_FAIL, "No se pudo conectar. Revisa la IP, Radmin VPN y el firewall del anfitrion.");
		return;
	}
	BOOL nodelay = TRUE;
	setsockopt(sock, IPPROTO_TCP, TCP_NODELAY, (const char*)&nodelay, sizeof(nodelay));
	{
		std::lock_guard<std::mutex> lock(g_netMx);
		auto peer = std::make_unique<Peer>();
		peer->sock = sock;
		peer->id = 0;
		QueueFrame(*peer, MSG_HELLO, name);
		g_peers.push_back(std::move(peer));
		PushInbox(-1, MSG_INFO, "Conectado, esperando al anfitrion...");
	}
	NetLoop();
}

static void Disconnect()
{
	g_netRun = false;
	if (g_netThread)
	{
		if (g_netThread->joinable())
			g_netThread->join();
		delete g_netThread;
		g_netThread = nullptr;
	}
	std::lock_guard<std::mutex> lock(g_netMx);
	for (auto& peer : g_peers)
		closesocket(peer->sock);
	g_peers.clear();
	g_inbox.clear();
	if (g_listen != INVALID_SOCKET)
	{
		closesocket(g_listen);
		g_listen = INVALID_SOCKET;
	}
	g_role = 0;
	g_myId = 0;
	g_nextId = 1;
	g_players.clear();
	g_lastLevel.clear();
	g_collision = false;
	g_anyPick = false;
	g_raceMode = false;
	g_racePhase = RACE_NONE;
	g_raceLoading = false;
	g_raceReady.clear();
	g_raceOrder.clear();
	g_playerLevel.clear();
}

static bool StartHost(int port, std::string& error)
{
	SOCKET sock = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
	if (sock == INVALID_SOCKET)
	{
		error = "No se pudo crear el socket";
		return false;
	}
	BOOL reuse = TRUE;
	setsockopt(sock, SOL_SOCKET, SO_REUSEADDR, (const char*)&reuse, sizeof(reuse));
	sockaddr_in address{};
	address.sin_family = AF_INET;
	address.sin_addr.s_addr = htonl(INADDR_ANY);
	address.sin_port = htons((u_short)port);
	if (bind(sock, (sockaddr*)&address, sizeof(address)) != 0 || listen(sock, 8) != 0)
	{
		closesocket(sock);
		error = "No se pudo abrir el puerto " + std::to_string(port) + " (esta en uso?)";
		return false;
	}
	SetNonBlocking(sock);
	g_listen = sock;
	g_netRun = true;
	g_netThread = new std::thread(NetLoop);
	return true;
}

static void StartClient(const std::string& ip, int port, const std::string& name)
{
	g_netRun = true;
	g_netThread = new std::thread(ClientThread, ip, port, name);
}

static std::string LocalIps()
{
	char host[256];
	if (gethostname(host, sizeof(host)) != 0)
		return "";
	addrinfo hints{};
	addrinfo* result = nullptr;
	hints.ai_family = AF_INET;
	std::string text;
	if (getaddrinfo(host, nullptr, &hints, &result) == 0)
	{
		for (addrinfo* item = result; item; item = item->ai_next)
		{
			char ip[64];
			inet_ntop(AF_INET, &((sockaddr_in*)item->ai_addr)->sin_addr, ip, sizeof(ip));
			if (!text.empty())
				text += "  ";
			text += ip;
		}
		freeaddrinfo(result);
	}
	return text;
}

// ======================= NIVEL COMPARTIDO =======================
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

// Devuelve el nivel actual como texto, o "" si no hay nivel cargado
static std::string BuildSnapshot()
{
	std::string id = Text(Call("variable_global_get", { RValue("level_id") }));
	if (id.empty() || id == "0")
		return "";
	std::string out;
	for (const char* key : kLevelKeys)
	{
		RValue value = Call("variable_global_get", { RValue(key) });
		bool isText = Call("is_string", { value }).ToBoolean();
		std::string text = isText ? value.ToString() : Text(value);
		out += std::string(key) + "\t" + (isText ? "s" : "n") + "\t" + Escape(text) + "\n";
	}
	return out;
}

static std::string ApplySnapshot(const std::string& data)
{
	std::istringstream stream(data);
	std::string line;
	int count = 0;
	while (std::getline(stream, line))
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
	if (count == 0)
		return "El nivel recibido esta vacio";
	Call("room_goto", { Call("asset_get_index", { RValue("rm_guardabot_play") }) });
	return "Nivel cargado (" + std::to_string(count) + " variables), entrando a la sala";
}

static std::string SaveLevel()
{
	std::string snap = BuildSnapshot();
	if (snap.empty())
		return "No hay nivel cargado (entra a uno primero)";
	std::ofstream file("smmwe_level_snapshot.txt", std::ios::trunc | std::ios::binary);
	file << snap;
	return "Nivel guardado (" + std::to_string(snap.size()) + " bytes)";
}

static std::string LoadLevel()
{
	std::ifstream file("smmwe_level_snapshot.txt", std::ios::binary);
	if (!file)
		return "No hay smmwe_level_snapshot.txt (usa F10 antes)";
	std::stringstream all;
	all << file.rdbuf();
	return ApplySnapshot(all.str());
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

// Lista que objetos hay vivos en la sala (para decidir que sincronizar: enemigos, monedas, powerups)
static void DumpInstances()
{
	Log("== INSTANCIAS POR OBJETO ==");
	for (int i = 0; i < 1500; i++)
	{
		std::string name = Call("object_get_name", { RValue(i) }).ToString();
		if (name.empty() || name == "<undefined>")
			break;
		int count = Call("instance_number", { RValue(i) }).ToInt32();
		if (count <= 0)
			continue;
		RValue inst = Call("instance_find", { RValue(i), RValue(0) });
		std::string parent = Call("object_get_name", { Call("object_get_parent", { RValue(i) }) }).ToString();
		std::string line = name + " x" + std::to_string(count) + " | padre=" + parent +
			" | x=" + Text(Call("variable_instance_get", { inst, RValue("x") })) +
			" y=" + Text(Call("variable_instance_get", { inst, RValue("y") })) + " | vars:";
		RValue names = Call("variable_instance_get_names", { inst });
		int total = Call("array_length", { names }).ToInt32();
		for (int v = 0; v < total && v < 60; v++)
		{
			std::string key = Call("array_get", { names, RValue(v) }).ToString();
			if (!Secret(key))
				line += " " + key;
		}
		Log(line);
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

// ======================= ESTADO DEL MOD =======================
struct Ghost
{
	std::string room, sprite, appliedSprite;
	double x = 0, y = 0, xs = 1, ys = 1, image = 0;
	double left = 0, right = 0, top = 0, bottom = 0; // caja de colision en la sala
	ULONGLONG time = 0;
};

static std::map<int, Ghost> g_ghosts;
static std::map<int, RValue> g_elements; // elementos de sprite de cada jugador remoto
static std::vector<std::pair<std::string, ULONGLONG>> g_chat;
static struct { bool ok = false; double x = 0, y = 0, w = 0, h = 0; } g_cam;

static bool g_menuOpen = false, g_chatOpen = false, g_focusChat = false;
static char g_nameBuf[32] = "Jugador";
static char g_ipBuf[64] = "26.";
static char g_portBuf[8] = "25640";
static char g_chatBuf[200] = "";
static float g_cursorPixel = 3.0f; // pixeles de pantalla por cada pixel del dibujo del cursor
static std::string g_platformObject = "obj_solidtop"; // objeto del juego usado como suelo sobre otros jugadores
static std::string g_localIps;
static bool g_pixelOk = false, g_pixelBroken = false; // el boton del juego se ve sin tapar (por pixeles)
static bool g_onlineReady = false;      // el boton "Online LAN" solo se muestra cuando los botones del juego ya estan a la vista
static ULONGLONG g_roomEnteredAt = 0;   // cuando entramos a la sala actual
static bool OnlineShown() { return g_onlineReady && (g_pixelBroken || g_pixelOk); }

static void AddChat(const std::string& text)
{
	g_chat.push_back({ text, GetTickCount64() });
	if (g_chat.size() > 50)
		g_chat.erase(g_chat.begin());
}

static void LoadConfig()
{
	std::ifstream file("smmwe_online.cfg");
	std::string name, ip, port;
	if (std::getline(file, name) && std::getline(file, ip) && std::getline(file, port))
	{
		snprintf(g_nameBuf, sizeof(g_nameBuf), "%s", name.c_str());
		snprintf(g_ipBuf, sizeof(g_ipBuf), "%s", ip.c_str());
		snprintf(g_portBuf, sizeof(g_portBuf), "%s", port.c_str());
		std::string platform;
		if (std::getline(file, platform) && !platform.empty())
			g_platformObject = Clean(platform, 60);
		std::string cursorSize;
		if (std::getline(file, cursorSize))
		{
			float value = (float)atof(cursorSize.c_str());
			if (value >= 1.0f && value <= 8.0f)
				g_cursorPixel = value;
		}
	}
}

static void SaveConfig()
{
	std::ofstream file("smmwe_online.cfg", std::ios::trunc);
	file << g_nameBuf << "\n" << g_ipBuf << "\n" << g_portBuf << "\n" << g_platformObject << "\n" << g_cursorPixel << "\n";
}

static void BroadcastPlayers()
{
	std::string list;
	for (auto& item : g_players)
		list += std::to_string(item.first) + "\t" + item.second + "\n";
	Broadcast(MSG_PLAYERS, list);
}

static void SendConfig(int to = -1)
{
	std::string data = std::string("collision\t") + (g_collision ? "1" : "0") + "\nanypick\t" + (g_anyPick ? "1" : "0") + "\nrace\t" + (g_raceMode ? "1" : "0") + "\n";
	if (to < 0)
		Broadcast(MSG_CONFIG, data);
	else
		SendTo(to, MSG_CONFIG, data);
}

// Aplica un nivel recibido de otro jugador y evita que lo reenviemos como si lo hubieramos elegido nosotros
static std::string ApplyReceivedLevel(const std::string& snapshot)
{
	g_suppressUntil = GetTickCount64() + 12000;
	return ApplySnapshot(snapshot);
}

// Solo el anfitrion: atiende "quiero ir al nivel del jugador X"
static void HostHandleRequest(int requester, int target)
{
	if (target == 0)
	{
		if (requester == 0)
			return;
		std::string snap = (g_room == "rm_guardabot_play") ? BuildSnapshot() : "";
		if (snap.empty())
			SendTo(requester, MSG_CHAT, "[Sistema] El anfitrion no esta en un nivel");
		else
			SendTo(requester, MSG_LEVEL, snap);
	}
	else
		SendTo(target, MSG_REQUEST, std::to_string(requester));
}

static void GoToPlayer(int target)
{
	if (g_role == 1)
		HostHandleRequest(0, target);
	else if (g_role == 2)
		SendTo(0, MSG_REQUEST, std::to_string(target));
}

// ======================= MODO CARRERA =======================
// Todos cargan el nivel, esperan a que el anfitrion confirme que estan listos, cuenta atras de 3 s y gana quien llegue primero a la meta.
static bool RaceBlocked()
{
	return g_raceMode && g_role != 0 && g_room == "rm_guardabot_play" &&
		(g_raceLoading || g_racePhase == RACE_WAITING || g_racePhase == RACE_COUNTDOWN);
}

static void RaceReset()
{
	g_racePhase = RACE_NONE;
	g_raceLoading = false;
	g_raceFinished = false;
	g_spawnSet = false;
	g_raceReady.clear();
	g_raceOrder.clear();
}

static void RaceStartCountdown(int ms)
{
	g_racePhase = RACE_COUNTDOWN;
	g_raceGoAt = GetTickCount64() + ms;
}

static std::string PlayerName(int id)
{
	auto found = g_players.find(id);
	return found != g_players.end() ? found->second : "?";
}

static void HostCheckRaceStart()
{
	if (g_role != 1 || g_racePhase != RACE_WAITING)
		return;
	bool all = true;
	for (auto& item : g_players)
		if (!g_raceReady.count(item.first))
			all = false;
	if (all || GetTickCount64() - g_raceWaitStart > 15000)
	{
		Broadcast(MSG_RACE, "go\t3000");
		RaceStartCountdown(3000);
	}
}

static void RaceBegin()
{
	g_raceLoading = false;
	g_racePhase = RACE_WAITING;
	g_raceWaitStart = GetTickCount64();
	g_spawnSet = false;
	g_raceFinished = false;
	if (g_role == 1)
	{
		g_raceReady.insert(0);
		HostCheckRaceStart();
	}
	else
		SendTo(0, MSG_READY, "");
	AddChat("[Carrera] Esperando a los demas jugadores...");
}

static void HostHandleFinish(int id, int ms)
{
	for (int placed : g_raceOrder)
		if (placed == id)
			return;
	g_raceOrder.push_back(id);
	int position = (int)g_raceOrder.size();
	char seconds[32];
	snprintf(seconds, sizeof(seconds), "%.2f", ms / 1000.0);
	std::string line = "[Carrera] " + std::to_string(position) + ". " + PlayerName(id) + " (" + seconds + " s)";
	AddChat(line);
	Broadcast(MSG_CHAT, line);
	if (position == 1)
	{
		g_raceBanner = PlayerName(id) + " gana la carrera!";
		g_raceBannerUntil = GetTickCount64() + 6000;
		Broadcast(MSG_RACE, "banner\t" + g_raceBanner);
	}
}

static void SendChat(const std::string& message)
{
	if (g_role == 1)
	{
		std::string composed = g_myName + ": " + message;
		AddChat(composed);
		Broadcast(MSG_CHAT, composed);
	}
	else if (g_role == 2)
		SendTo(0, MSG_CHAT, message);
}

static void DoHost()
{
	g_myName = Clean(g_nameBuf, 20);
	if (g_myName.empty())
		g_myName = "Jugador";
	int port = atoi(g_portBuf);
	if (port < 1024 || port > 65535)
	{
		g_status = "Puerto no valido (usa 1024 a 65535)";
		return;
	}
	SaveConfig();
	std::string error;
	if (!StartHost(port, error))
	{
		g_status = error;
		return;
	}
	g_role = 1;
	g_myId = 0;
	g_players.clear();
	g_players[0] = g_myName;
	g_localIps = LocalIps();
	g_status = "Sala creada en el puerto " + std::to_string(port) + ". Los demas se unen con tu IP de Radmin.";
	AddChat("[Sistema] Sala creada");
}

static void DoJoin()
{
	g_myName = Clean(g_nameBuf, 20);
	if (g_myName.empty())
		g_myName = "Jugador";
	int port = atoi(g_portBuf);
	std::string ip = Clean(g_ipBuf, 63);
	if (port < 1024 || port > 65535 || ip.empty())
	{
		g_status = "Revisa la IP y el puerto";
		return;
	}
	SaveConfig();
	g_role = 2;
	g_players.clear();
	g_status = "Conectando a " + ip + "...";
	StartClient(ip, port, g_myName);
}

static void ProcessNet()
{
	std::deque<Inbound> items;
	{
		std::lock_guard<std::mutex> lock(g_netMx);
		items.swap(g_inbox);
	}
	bool mustDisconnect = false;
	for (auto& m : items)
	{
		switch (m.type)
		{
		case MSG_INFO:
			g_status = m.data;
			break;
		case MSG_FAIL:
			g_status = m.data;
			mustDisconnect = true;
			break;
		case MSG_HELLO:
			if (g_role == 1)
			{
				std::string name = Clean(m.data, 20);
				if (name.empty())
					name = "Jugador" + std::to_string(m.from);
				g_players[m.from] = name;
				SendTo(m.from, MSG_WELCOME, std::to_string(m.from));
				BroadcastPlayers();
				AddChat("[Sistema] " + name + " se unio");
				Broadcast(MSG_CHAT, "[Sistema] " + name + " se unio");
				SendConfig(m.from);
				if (!g_lastLevel.empty())
					SendTo(m.from, MSG_LEVEL, g_lastLevel);
			}
			break;
		case MSG_WELCOME:
			if (g_role == 2)
			{
				g_myId = atoi(m.data.c_str());
				g_status = "Conectado. Espera a que el anfitrion elija un nivel.";
			}
			break;
		case MSG_PLAYERS:
			if (g_role == 2)
			{
				g_players.clear();
				for (auto& line : Split(m.data, '\n'))
				{
					auto parts = Split(line, '\t');
					if (parts.size() >= 2)
						g_players[atoi(parts[0].c_str())] = parts[1];
				}
			}
			break;
		case MSG_CHAT:
			if (g_role == 1)
			{
				auto found = g_players.find(m.from);
				std::string composed = (found != g_players.end() ? found->second : "?") + ": " + Clean(m.data, 180);
				AddChat(composed);
				Broadcast(MSG_CHAT, composed);
			}
			else if (g_role == 2)
				AddChat(m.data);
			break;
		case MSG_CONFIG:
			if (g_role == 2)
			{
				bool oldCollision = g_collision, oldAnyPick = g_anyPick, oldRace = g_raceMode;
				for (auto& line : Split(m.data, '\n'))
				{
					auto parts = Split(line, '\t');
					if (parts.size() < 2)
						continue;
					if (parts[0] == "collision") g_collision = parts[1] == "1";
					if (parts[0] == "anypick") g_anyPick = parts[1] == "1";
					if (parts[0] == "race") g_raceMode = parts[1] == "1";
				}
				if (oldCollision != g_collision)
					AddChat(std::string("[Sistema] Colision entre jugadores: ") + (g_collision ? "activada" : "desactivada"));
				if (oldAnyPick != g_anyPick)
					AddChat(std::string("[Sistema] Cualquiera elige nivel: ") + (g_anyPick ? "si" : "no"));
				if (oldRace != g_raceMode)
					AddChat(std::string("[Sistema] Modo carrera: ") + (g_raceMode ? "activado" : "desactivado"));
			}
			break;
		case MSG_LEVEL:
			if (g_role == 2)
			{
				g_status = ApplyReceivedLevel(m.data);
				AddChat("[Sistema] Se abrio un nivel");
			}
			break;
		case MSG_SUBMIT:
			if (g_role == 1 && g_anyPick && !m.data.empty())
			{
				auto found = g_players.find(m.from);
				std::string who = found != g_players.end() ? found->second : "Alguien";
				g_lastLevel = m.data;
				Broadcast(MSG_LEVEL, m.data, m.from);
				AddChat("[Sistema] " + who + " eligio un nivel");
				Broadcast(MSG_CHAT, "[Sistema] " + who + " eligio un nivel");
				g_status = ApplyReceivedLevel(m.data);
			}
			break;
		case MSG_RACE:
		{
			auto parts = Split(m.data, '\t');
			if (parts.empty())
				break;
			if (parts[0] == "go" && g_role == 2 && g_racePhase == RACE_WAITING)
				RaceStartCountdown(parts.size() > 1 ? atoi(parts[1].c_str()) : 3000);
			else if (parts[0] == "banner" && parts.size() > 1)
			{
				g_raceBanner = parts[1];
				g_raceBannerUntil = GetTickCount64() + 6000;
			}
			break;
		}
		case MSG_READY:
			if (g_role == 1 && g_raceMode)
			{
				if (g_racePhase == RACE_WAITING || g_racePhase == RACE_NONE)
				{
					g_raceReady.insert(m.from);
					HostCheckRaceStart();
				}
				else
					SendTo(m.from, MSG_RACE, "go\t3000"); // llego tarde: empieza ya
			}
			break;
		case MSG_FINISH:
			if (g_role == 1 && g_raceMode)
				HostHandleFinish(m.from, atoi(m.data.c_str()));
			break;
		case MSG_STATUS:
		{
			// cliente -> anfitrion: "idNivel \t nombre" ; anfitrion -> clientes: "id \t idNivel \t nombre"
			auto parts = Split(m.data, '\t');
			size_t offset = (g_role == 2) ? 1 : 0;
			int id = (g_role == 2) ? (parts.empty() ? -1 : atoi(parts[0].c_str())) : m.from;
			if (id < 0)
				break;
			PlayerLevel info;
			info.id = parts.size() > offset ? parts[offset] : "";
			info.name = parts.size() > offset + 1 ? parts[offset + 1] : "";
			g_playerLevel[id] = info;
			if (g_role == 1)
				Broadcast(MSG_STATUS, std::to_string(id) + "\t" + m.data, m.from);
			break;
		}
		case MSG_REQUEST:
			if (g_role == 1)
				HostHandleRequest(m.from, atoi(m.data.c_str()));
			else if (g_role == 2)
			{
				std::string snap = (g_room == "rm_guardabot_play") ? BuildSnapshot() : "";
				SendTo(0, MSG_LEVELDATA, m.data + "\t" + snap);
			}
			break;
		case MSG_LEVELDATA:
			if (g_role == 1)
			{
				size_t tab = m.data.find('\t');
				if (tab == std::string::npos)
					break;
				int to = atoi(m.data.substr(0, tab).c_str());
				std::string snap = m.data.substr(tab + 1);
				if (snap.empty())
				{
					if (to == 0)
						AddChat("[Sistema] Ese jugador ya no esta en un nivel");
					else
						SendTo(to, MSG_CHAT, "[Sistema] Ese jugador ya no esta en un nivel");
				}
				else if (to == 0)
					g_status = ApplyReceivedLevel(snap);
				else
					SendTo(to, MSG_LEVEL, snap);
			}
			break;
		case MSG_POS:
		{
			// de cliente a anfitrion: sala x y xs ys sprite img ; de anfitrion a clientes: id + lo mismo
			auto parts = Split(m.data, '\t');
			int id = m.from;
			size_t offset = 0;
			if (g_role == 2)
			{
				id = parts.empty() ? -1 : atoi(parts[0].c_str());
				offset = 1;
			}
			if (parts.size() < offset + 11 || id < 0)
				break;
			Ghost& ghost = g_ghosts[id];
			ghost.room = parts[offset];
			ghost.x = atof(parts[offset + 1].c_str());
			ghost.y = atof(parts[offset + 2].c_str());
			ghost.xs = atof(parts[offset + 3].c_str());
			ghost.ys = atof(parts[offset + 4].c_str());
			ghost.sprite = parts[offset + 5];
			ghost.image = atof(parts[offset + 6].c_str());
			ghost.left = atof(parts[offset + 7].c_str());
			ghost.right = atof(parts[offset + 8].c_str());
			ghost.top = atof(parts[offset + 9].c_str());
			ghost.bottom = atof(parts[offset + 10].c_str());
			ghost.time = GetTickCount64();
			if (g_role == 1)
				Broadcast(MSG_POS, std::to_string(id) + "\t" + m.data, m.from);
			break;
		}
		case MSG_BYE:
			if (g_role == 1)
			{
				auto found = g_players.find(m.from);
				if (found != g_players.end())
				{
					AddChat("[Sistema] " + found->second + " salio");
					Broadcast(MSG_CHAT, "[Sistema] " + found->second + " salio");
					g_players.erase(found);
				}
				g_ghosts.erase(m.from);
				g_playerLevel.erase(m.from);
				BroadcastPlayers();
			}
			else if (g_role == 2)
			{
				g_status = "Se perdio la conexion con el anfitrion";
				mustDisconnect = true;
			}
			break;
		}
	}
	if (mustDisconnect)
	{
		std::string keep = g_status;
		Disconnect();
		g_status = keep;
		g_ghosts.clear();
	}
}

// ======================= INTERFAZ (ImGui) =======================
static WNDPROC g_oldProc = nullptr;
static HWND g_hwnd = nullptr;
static ULONGLONG g_skipCharUntil = 0;

// Zona del boton "Juego Local" en la pantalla de Niveles Mundiales (fracciones de la ventana)
static bool InOnlineButton(float fx, float fy)
{
	return g_room == "rm_course_world" && OnlineShown() && fx >= 0.1378f && fx <= 0.4725f && fy >= 0.686f && fy <= 0.853f;
}

static ImGuiKey MapKey(WPARAM w)
{
	switch (w)
	{
	case VK_BACK: return ImGuiKey_Backspace;
	case VK_RETURN: return ImGuiKey_Enter;
	case VK_DELETE: return ImGuiKey_Delete;
	case VK_LEFT: return ImGuiKey_LeftArrow;
	case VK_RIGHT: return ImGuiKey_RightArrow;
	case VK_UP: return ImGuiKey_UpArrow;
	case VK_DOWN: return ImGuiKey_DownArrow;
	case VK_HOME: return ImGuiKey_Home;
	case VK_END: return ImGuiKey_End;
	case VK_TAB: return ImGuiKey_Tab;
	}
	if (w >= 'A' && w <= 'Z')
		return (ImGuiKey)(ImGuiKey_A + (int)(w - 'A'));
	return ImGuiKey_None;
}

static LRESULT CALLBACK HookWndProc(HWND hwnd, UINT msg, WPARAM w, LPARAM l)
{
	if (ImGui::GetCurrentContext())
	{
		ImGuiIO& io = ImGui::GetIO();
		bool capture = g_menuOpen || g_chatOpen;
		switch (msg)
		{
		case WM_LBUTTONDOWN:
		case WM_LBUTTONDBLCLK:
			if (!capture)
			{
				RECT rc;
				GetClientRect(hwnd, &rc);
				if (rc.right > 0 && rc.bottom > 0 &&
					InOnlineButton((float)(short)LOWORD(l) / rc.right, (float)(short)HIWORD(l) / rc.bottom))
				{
					g_menuOpen = true;
					return 0;
				}
				break;
			}
			io.AddMouseButtonEvent(0, true);
			return 0;
		case WM_LBUTTONUP:
			io.AddMouseButtonEvent(0, false); // siempre, para que no quede "pulsado"
			if (capture) return 0;
			break;
		case WM_RBUTTONDOWN:
		case WM_RBUTTONDBLCLK:
			if (capture) { io.AddMouseButtonEvent(1, true); return 0; }
			break;
		case WM_RBUTTONUP:
			io.AddMouseButtonEvent(1, false);
			if (capture) return 0;
			break;
		case WM_MOUSEWHEEL:
			if (capture) { io.AddMouseWheelEvent(0.0f, (float)GET_WHEEL_DELTA_WPARAM(w) / 120.0f); return 0; }
			break;
		case WM_CHAR:
			if (capture)
			{
				// Descarta solo la "t" de la tecla que abrio el chat
				if ((w == 't' || w == 'T') && GetTickCount64() < g_skipCharUntil)
					g_skipCharUntil = 0;
				else
					io.AddInputCharacterUTF16((ImWchar16)w);
				return 0;
			}
			break;
		case WM_KEYDOWN:
		case WM_SYSKEYDOWN:
		case WM_KEYUP:
		case WM_SYSKEYUP:
		{
			bool down = (msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN);
			bool repeat = (l & (1 << 30)) != 0;
			if (!down)
			{
				// Las teclas soltadas siempre se avisan, si no la interfaz cree que siguen pulsadas
				ImGuiKey key = MapKey(w);
				if (key != ImGuiKey_None) io.AddKeyEvent(key, false);
				if (w == VK_CONTROL) io.AddKeyEvent(ImGuiMod_Ctrl, false);
				if (w == VK_SHIFT) io.AddKeyEvent(ImGuiMod_Shift, false);
				if (w == VK_MENU) io.AddKeyEvent(ImGuiMod_Alt, false);
				if (capture) return 0;
				break;
			}
			if (!capture)
			{
				if (!repeat && w == 'T' && g_role != 0 && g_room != "rm_niveles_mundiales")
				{
					g_chatOpen = true;
					g_focusChat = true;
					g_skipCharUntil = GetTickCount64() + 150;
					return 0;
				}
				// Durante la espera y la cuenta atras de la carrera no se puede mover a Mario
				if (RaceBlocked() && w != VK_ESCAPE && !(w >= VK_F1 && w <= VK_F12) && w != 'T')
					return 0;
				break;
			}
			if (w == VK_ESCAPE)
			{
				g_menuOpen = false;
				g_chatOpen = false;
				g_chatBuf[0] = 0;
				return 0;
			}
			ImGuiKey key = MapKey(w);
			if (key != ImGuiKey_None)
				io.AddKeyEvent(key, true);
			if (w == VK_CONTROL) io.AddKeyEvent(ImGuiMod_Ctrl, true);
			if (w == VK_SHIFT) io.AddKeyEvent(ImGuiMod_Shift, true);
			if (w == VK_MENU) io.AddKeyEvent(ImGuiMod_Alt, true);
			return 0;
		}
		}
	}
	return CallWindowProcW(g_oldProc, hwnd, msg, w, l);
}

static ImVec4 Rgb(int r, int g, int b, int a = 255)
{
	return ImVec4(r / 255.0f, g / 255.0f, b / 255.0f, a / 255.0f);
}

static const ImU32 kPlayerColors[] = { IM_COL32(255, 80, 80, 255), IM_COL32(80, 160, 255, 255), IM_COL32(80, 220, 120, 255),
	IM_COL32(255, 200, 60, 255), IM_COL32(200, 100, 255, 255), IM_COL32(255, 140, 200, 255), IM_COL32(120, 230, 230, 255), IM_COL32(255, 255, 255, 255) };

static float g_styleScale = 0.0f;

// Colores y formas parecidos a los menus del juego
static void ApplyStyle(float scale)
{
	ImGuiStyle& st = ImGui::GetStyle();
	st = ImGuiStyle();
	ImGui::StyleColorsDark(&st);
	st.WindowRounding = 18; st.FrameRounding = 12; st.GrabRounding = 8; st.PopupRounding = 10;
	st.WindowBorderSize = 0; st.FrameBorderSize = 0;
	st.WindowPadding = ImVec2(30, 26); st.FramePadding = ImVec2(16, 12); st.ItemSpacing = ImVec2(14, 16);
	st.MouseCursorScale = 1.6f;
	st.Colors[ImGuiCol_WindowBg] = Rgb(14, 30, 66, 248);
	st.Colors[ImGuiCol_Text] = Rgb(255, 255, 255);
	st.Colors[ImGuiCol_FrameBg] = Rgb(8, 18, 44);
	st.Colors[ImGuiCol_FrameBgHovered] = Rgb(18, 40, 86);
	st.Colors[ImGuiCol_FrameBgActive] = Rgb(24, 52, 108);
	st.Colors[ImGuiCol_TextSelectedBg] = Rgb(48, 191, 160, 140);
	st.Colors[ImGuiCol_Separator] = Rgb(60, 90, 150, 120);
	st.ScaleAllSizes(scale);
	g_styleScale = scale;
}

static bool BigButton(const char* label, ImVec4 color, ImVec2 size)
{
	ImVec4 hover(color.x + 0.12f > 1 ? 1 : color.x + 0.12f, color.y + 0.12f > 1 ? 1 : color.y + 0.12f,
		color.z + 0.12f > 1 ? 1 : color.z + 0.12f, 1.0f);
	ImVec4 active(color.x * 0.8f, color.y * 0.8f, color.z * 0.8f, 1.0f);
	ImGui::PushStyleColor(ImGuiCol_Button, color);
	ImGui::PushStyleColor(ImGuiCol_ButtonHovered, hover);
	ImGui::PushStyleColor(ImGuiCol_ButtonActive, active);
	bool pressed = ImGui::Button(label, size);
	ImGui::PopStyleColor(3);
	if (ImGui::IsItemHovered())
		ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
	return pressed;
}

static void CenteredText(const char* text, ImVec4 color)
{
	float width = ImGui::CalcTextSize(text).x;
	ImGui::SetCursorPosX((ImGui::GetWindowWidth() - width) * 0.5f);
	ImGui::TextColored(color, "%s", text);
}

static ImVec2 SizedTextSize(const char* text, float size)
{
	return ImGui::GetFont()->CalcTextSizeA(size, 100000.0f, 0.0f, text);
}

// ======================= MENU ONLINE (estilo pantalla completa) =======================
static bool IsPlayRoom();
static const ImU32 kOrange = IM_COL32(219, 122, 0, 255);
static const ImU32 kNavy = IM_COL32(27, 31, 94, 255);
static const ImU32 kYellow = IM_COL32(255, 204, 0, 255);
static const ImU32 kYellowHover = IM_COL32(255, 222, 70, 255);
static const ImU32 kYellowShadow = IM_COL32(168, 118, 0, 255);
static const ImU32 kBrown = IM_COL32(88, 30, 14, 255);
static const ImU32 kMaroon = IM_COL32(110, 30, 34, 255);
static const ImU32 kWhite = IM_COL32(255, 255, 255, 255);
static const ImU32 kSoftWhite = IM_COL32(255, 240, 200, 255);

static void DrawWifiIcon(ImDrawList* d, ImVec2 c, float s, ImU32 col)
{
	for (int i = 1; i <= 3; i++)
	{
		d->PathArcTo(c, s * i * 0.42f, -2.36f, -0.79f, 20);
		d->PathStroke(col, 0, s * 0.15f);
	}
	d->AddCircleFilled(c, s * 0.13f, col);
}

static void DrawChevrons(ImDrawList* d, ImVec2 c, float s, ImU32 col)
{
	for (int i = 0; i < 3; i++)
	{
		float x = c.x + i * s * 0.32f;
		d->AddLine(ImVec2(x, c.y - s * 0.4f), ImVec2(x + s * 0.28f, c.y), col, s * 0.13f);
		d->AddLine(ImVec2(x + s * 0.28f, c.y), ImVec2(x, c.y + s * 0.4f), col, s * 0.13f);
	}
}

static void DrawBackArrow(ImDrawList* d, ImVec2 c, float s, ImU32 col)
{
	d->AddLine(ImVec2(c.x - s * 0.45f, c.y), ImVec2(c.x + s * 0.45f, c.y), col, s * 0.16f);
	d->AddLine(ImVec2(c.x - s * 0.45f, c.y), ImVec2(c.x - s * 0.08f, c.y - s * 0.37f), col, s * 0.16f);
	d->AddLine(ImVec2(c.x - s * 0.45f, c.y), ImVec2(c.x - s * 0.08f, c.y + s * 0.37f), col, s * 0.16f);
}

// style: 0 amarillo, 1 granate, 2 amarillo apagado (solo lectura). icon: 0 nada, 1 wifi, 2 chevrones
static bool MenuButton(const char* id, const char* label, ImVec2 pos, ImVec2 size, float u, int style, int icon)
{
	ImGui::SetCursorScreenPos(pos);
	bool pressed = ImGui::InvisibleButton(id, size);
	bool hovered = ImGui::IsItemHovered() && style != 2;
	bool held = ImGui::IsItemActive() && style != 2;
	if (hovered)
		ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
	ImDrawList* d = ImGui::GetWindowDrawList();
	ImU32 fill = style == 1 ? IM_COL32(150, 44, 48, 255) : (style == 2 ? IM_COL32(222, 178, 40, 255) : kYellow);
	ImU32 shadow = style == 1 ? IM_COL32(70, 16, 20, 255) : kYellowShadow;
	ImU32 text = style == 1 ? kWhite : (style == 2 ? IM_COL32(130, 84, 40, 255) : kBrown);
	if (hovered)
		fill = style == 1 ? IM_COL32(180, 58, 62, 255) : kYellowHover;
	float rad = 9.0f * u, lift = held ? 2.0f * u : 0.0f;
	d->AddRectFilled(ImVec2(pos.x, pos.y + 5 * u), ImVec2(pos.x + size.x, pos.y + size.y + 5 * u), shadow, rad);
	d->AddRectFilled(ImVec2(pos.x, pos.y + lift), ImVec2(pos.x + size.x, pos.y + size.y + lift), fill, rad);
	float fs = 28.0f * u;
	ImVec2 ts = SizedTextSize(label, fs);
	float tx = pos.x + (size.x - ts.x) * 0.5f + (icon ? 18.0f * u : 0.0f);
	float ty = pos.y + (size.y - ts.y) * 0.5f + lift;
	if (icon == 1)
		DrawWifiIcon(d, ImVec2(pos.x + 36.0f * u, pos.y + size.y * 0.62f + lift), 30.0f * u, text);
	if (icon == 2)
		DrawChevrons(d, ImVec2(pos.x + 28.0f * u, pos.y + size.y * 0.5f + lift), 34.0f * u, text);
	d->AddText(ImGui::GetFont(), fs, ImVec2(tx, ty), text, label);
	return pressed && style != 2;
}

static void MenuText(ImDrawList* d, const char* text, float size, ImVec2 pos, ImU32 color, bool centered, float wrap = 0.0f)
{
	ImVec2 ts = SizedTextSize(text, size);
	if (centered)
		pos.x -= ts.x * 0.5f;
	d->AddText(ImGui::GetFont(), size, pos, color, text, nullptr, wrap);
}

static void BigText(ImDrawList* d, const char* text, float size, ImVec2 center, ImU32 color, float u)
{
	ImVec2 ts = SizedTextSize(text, size);
	ImVec2 pos(center.x - ts.x * 0.5f, center.y - ts.y * 0.5f);
	float o = 4.0f * u;
	for (int dx = -1; dx <= 1; dx++)
		for (int dy = -1; dy <= 1; dy++)
			if (dx || dy)
				d->AddText(ImGui::GetFont(), size, ImVec2(pos.x + dx * o, pos.y + dy * o), IM_COL32(0, 0, 0, 255), text);
	d->AddText(ImGui::GetFont(), size, pos, color, text);
}

static void DrawMenu(float u)
{
	const float bw = g_bw, bh = g_bh;
	ImGui::SetNextWindowPos(ImVec2(0, 0));
	ImGui::SetNextWindowSize(ImVec2(bw, bh));
	ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
	ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
	ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
	ImGui::Begin("##menu", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBackground);
	ImDrawList* d = ImGui::GetWindowDrawList();

	// Fondo y barra superior
	bool inLevel = IsPlayRoom();
	d->AddRectFilled(ImVec2(0, 0), ImVec2(bw, bh), inLevel ? IM_COL32(219, 122, 0, 238) : kOrange);
	float hdr = bh * 0.118f;
	d->AddRectFilled(ImVec2(0, 0), ImVec2(bw, hdr), kNavy);
	DrawWifiIcon(d, ImVec2(bw * 0.098f, hdr * 0.74f), 40.0f * u, kWhite);
	MenuText(d, "Online LAN", 44.0f * u, ImVec2(bw * 0.135f, hdr * 0.5f - 24.0f * u), kWhite, false);

	const float colL = bw * 0.30f, colR = bw * 0.70f, colW = bw * 0.38f;
	const float top = hdr;
	ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 9.0f * u);
	ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(14.0f * u, 10.0f * u));
	ImGui::PushStyleColor(ImGuiCol_FrameBg, IM_COL32(255, 244, 214, 255));
	ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, IM_COL32(255, 250, 230, 255));
	ImGui::PushStyleColor(ImGuiCol_FrameBgActive, IM_COL32(255, 255, 240, 255));
	ImGui::PushStyleColor(ImGuiCol_Text, kBrown);
	ImGui::PushStyleColor(ImGuiCol_TextSelectedBg, IM_COL32(255, 190, 40, 160));

	if (g_role == 0)
	{
		// Nombre y puerto
		float rowW = bw * 0.46f, rowX = (bw - rowW) * 0.5f;
		float nameW = rowW * 0.68f, portW = rowW * 0.28f;
		MenuText(d, "Tu nombre", 22.0f * u, ImVec2(rowX, top + bh * 0.035f), kSoftWhite, false);
		MenuText(d, "Puerto", 22.0f * u, ImVec2(rowX + rowW - portW, top + bh * 0.035f), kSoftWhite, false);
		ImGui::SetCursorScreenPos(ImVec2(rowX, top + bh * 0.075f));
		ImGui::SetNextItemWidth(nameW);
		ImGui::InputText("##name", g_nameBuf, sizeof(g_nameBuf));
		ImGui::SetCursorScreenPos(ImVec2(rowX + rowW - portW, top + bh * 0.075f));
		ImGui::SetNextItemWidth(portW);
		ImGui::InputText("##port", g_portBuf, sizeof(g_portBuf), ImGuiInputTextFlags_CharsDecimal);

		// Columnas
		float headY = top + bh * 0.235f;
		MenuText(d, "Crear sala", 34.0f * u, ImVec2(colL, headY), kWhite, true);
		MenuText(d, "Unirse a una sala", 34.0f * u, ImVec2(colR, headY), kWhite, true);
		MenuText(d, "Tu seras el anfitrion", 21.0f * u, ImVec2(colL, headY + 50.0f * u), kSoftWhite, true);
		MenuText(d, "IP del anfitrion (Radmin VPN, empieza por 26.)", 21.0f * u, ImVec2(colR, headY + 50.0f * u), kSoftWhite, true);
		ImGui::SetCursorScreenPos(ImVec2(colR - colW * 0.5f, headY + 88.0f * u));
		ImGui::SetNextItemWidth(colW);
		ImGui::InputText("##ip", g_ipBuf, sizeof(g_ipBuf));

		float btnY = headY + 170.0f * u;
		ImVec2 btnSize(colW, 80.0f * u);
		if (MenuButton("##host", "Crear sala", ImVec2(colL - colW * 0.5f, btnY), btnSize, u, 0, 1))
			DoHost();
		if (MenuButton("##join", "Unirse", ImVec2(colR - colW * 0.5f, btnY), btnSize, u, 0, 2))
			DoJoin();
		MenuText(d, "Si creas la sala, Windows puede pedir permiso en el firewall: acepta.", 20.0f * u,
			ImVec2(bw * 0.5f, btnY + 118.0f * u), kSoftWhite, true);
	}
	else
	{
		// Columna izquierda: jugadores
		float headY = top + bh * 0.05f;
		MenuText(d, "Jugadores", 34.0f * u, ImVec2(colL, headY), kWhite, true);
		float y = headY + 66.0f * u;
		float left = colL - colW * 0.5f;
		for (auto& item : g_players)
		{
			float r = 11.0f * u;
			d->AddCircleFilled(ImVec2(left + r, y + 22.0f * u), r, kPlayerColors[item.first % 8]);
			d->AddCircle(ImVec2(left + r, y + 22.0f * u), r, kWhite, 0, 2.0f * u);
			std::string name = item.second + (item.first == g_myId ? "  (tu)" : "");
			MenuText(d, name.c_str(), 28.0f * u, ImVec2(left + r * 2 + 14.0f * u, y + 6.0f * u), kWhite, false);
			auto level = g_playerLevel.find(item.first);
			if (level != g_playerLevel.end() && !level->second.id.empty())
			{
				std::string text = Clean(level->second.name.empty() ? level->second.id : level->second.name, 24);
				MenuText(d, text.c_str(), 19.0f * u, ImVec2(left + r * 2 + 14.0f * u, y + 38.0f * u), kSoftWhite, false);
				auto mine = g_playerLevel.find(g_myId);
				bool sameLevel = mine != g_playerLevel.end() && mine->second.id == level->second.id;
				if (item.first != g_myId && !sameLevel)
				{
					if (MenuButton((std::string("##go") + std::to_string(item.first)).c_str(), "Ir",
						ImVec2(left + colW - 100.0f * u, y + 4.0f * u), ImVec2(100.0f * u, 48.0f * u), u, 0, 0))
						GoToPlayer(item.first);
				}
			}
			y += 74.0f * u;
		}

		// Columna derecha: ajustes
		MenuText(d, g_role == 1 ? "Ajustes de la sala" : "Sala del anfitrion", 34.0f * u, ImVec2(colR, headY), kWhite, true);
		float rx = colR - colW * 0.5f;
		float ry = headY + 66.0f * u;
		std::string collision = std::string("Colision entre jugadores: ") + (g_collision ? "Si" : "No");
		if (MenuButton("##collision", collision.c_str(), ImVec2(rx, ry), ImVec2(colW, 62.0f * u), u, g_role == 1 ? 0 : 2, 0))
		{
			g_collision = !g_collision;
			SendConfig();
			AddChat(std::string("[Sistema] Colision entre jugadores: ") + (g_collision ? "activada" : "desactivada"));
		}
		std::string anyPick = std::string("Cualquiera elige nivel: ") + (g_anyPick ? "Si" : "No");
		if (MenuButton("##anypick", anyPick.c_str(), ImVec2(rx, ry + 78.0f * u), ImVec2(colW, 62.0f * u), u, g_role == 1 ? 0 : 2, 0))
		{
			g_anyPick = !g_anyPick;
			SendConfig();
			AddChat(std::string("[Sistema] Cualquiera elige nivel: ") + (g_anyPick ? "si" : "no"));
		}
		std::string race = std::string("Modo carrera: ") + (g_raceMode ? "Si" : "No");
		if (MenuButton("##race", race.c_str(), ImVec2(rx, ry + 156.0f * u), ImVec2(colW, 62.0f * u), u, g_role == 1 ? 0 : 2, 0))
		{
			g_raceMode = !g_raceMode;
			SendConfig();
			AddChat(std::string("[Sistema] Modo carrera: ") + (g_raceMode ? "activado" : "desactivado"));
		}
		float infoY = ry + 236.0f * u;
		if (g_role == 1 && !g_localIps.empty())
		{
			std::string ips = "Tus IPs: " + g_localIps;
			MenuText(d, ips.c_str(), 21.0f * u, ImVec2(rx, infoY), kSoftWhite, false, colW);
			infoY += 62.0f * u;
		}
		const char* hint = g_role == 1 ? "Elige un nivel en Niveles Mundiales y los demas entraran solos. T o F6 abren el chat."
			: "Cuando el anfitrion elija un nivel se abrira solo. T o F6 abren el chat.";
		MenuText(d, hint, 21.0f * u, ImVec2(rx, infoY), kSoftWhite, false, colW);
		if (MenuButton("##disconnect", "Desconectar", ImVec2(rx, bh * 0.8f), ImVec2(colW * 0.6f, 62.0f * u), u, 1, 0))
		{
			Disconnect();
			g_ghosts.clear();
			g_elements.clear();
			g_status = "Desconectado";
		}
	}

	ImGui::PopStyleColor(5);
	ImGui::PopStyleVar(2);

	// Estado abajo y boton de volver
	if (!g_status.empty())
		MenuText(d, g_status.c_str(), 22.0f * u, ImVec2(bw * 0.5f, bh * 0.925f), kWhite, true);
	float back = 78.0f * u;
	ImVec2 backPos(bw * 0.03f, bh - bh * 0.03f - back);
	ImGui::SetCursorScreenPos(backPos);
	bool backPressed = ImGui::InvisibleButton("##back", ImVec2(back, back));
	bool backHover = ImGui::IsItemHovered();
	if (backHover)
		ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
	d->AddRectFilled(backPos, ImVec2(backPos.x + back, backPos.y + back), backHover ? IM_COL32(135, 40, 44, 255) : kMaroon, 10.0f * u);
	d->AddRect(backPos, ImVec2(backPos.x + back, backPos.y + back), kWhite, 10.0f * u, 0, 3.0f * u);
	DrawBackArrow(d, ImVec2(backPos.x + back * 0.5f, backPos.y + back * 0.5f), back * 0.5f, kWhite);
	if (backPressed)
		g_menuOpen = false;

	ImGui::End();
	ImGui::PopStyleVar(3);
}

// Cursor propio (el diseno del usuario, 18x17 pixeles). Letras: R rojo, K negro, G gris, W blanco, . transparente
static const char* kCursorRows[] = {
	"..RR..............",
	".RKKR.............",
	"RKGGKR....RRRR....",
	"RKGWGKRRRRKKKKR...",
	".RKWWGKKKKGGGKKR..",
	".RKGWWGKGGWWWGKR..",
	"..RKGWWWWWWWWWKKR.",
	"...RKWWWWWWWKWWKR.",
	"..RKKKWWWWWKGWWKR.",
	"..RKWKKWWWKGWWWKKR",
	"..RKGWKWWWGWWWKGKR",
	"..RKKGWWWWWWWWWGKR",
	"...RKKGGWWWWWWGKR.",
	"....RKKKKKWWWGKR..",
	".....RRKKGGGGKR...",
	".......RKKKKKR....",
	"........RRRRR....."
};
static const int kCursorW = 18, kCursorH = 17;
static const int kCursorHotX = 3, kCursorHotY = 1; // punta del cursor dentro del dibujo

static ImU32 CursorColor(char c)
{
	switch (c)
	{
	case 'R': return IM_COL32(237, 28, 36, 255);
	case 'K': return IM_COL32(0, 0, 0, 255);
	case 'G': return IM_COL32(180, 180, 180, 255);
	case 'W': return IM_COL32(255, 255, 255, 255);
	}
	return 0;
}

static void DrawGameCursor(ImDrawList* d, ImVec2 mouse, float scale)
{
	float px = (float)(int)(g_cursorPixel * scale + 0.5f);
	if (px < 2.0f)
		px = 2.0f;
	float x0 = (float)(int)(mouse.x - kCursorHotX * px), y0 = (float)(int)(mouse.y - kCursorHotY * px);
	for (int y = 0; y < kCursorH; y++)
	{
		const char* row = kCursorRows[y];
		for (int x = 0; x < kCursorW;)
		{
			char c = row[x];
			int run = 1;
			while (x + run < kCursorW && row[x + run] == c)
				run++;
			if (c != '.')
				d->AddRectFilled(ImVec2(x0 + x * px, y0 + y * px), ImVec2(x0 + (x + run) * px, y0 + (y + 1) * px), CursorColor(c));
			x += run;
		}
	}
}

static void DrawUI()
{
	ImGuiIO& io = ImGui::GetIO();
	ImDrawList* fg = ImGui::GetForegroundDrawList();
	const float bw = g_bw, bh = g_bh;
	const float scale = bh / 648.0f;
	if (g_styleScale < scale * 0.99f || g_styleScale > scale * 1.01f)
		ApplyStyle(scale);
	io.FontGlobalScale = scale;
	io.MouseDrawCursor = false;
	bool wantCursor = g_menuOpen; // el cursor del juego queda tapado por el menu y por el boton Online LAN

	// Caja de informacion arriba a la izquierda (se oculta con el menu abierto)
	if (!g_menuOpen)
	{
		std::string info = "SMMWE Online - F7: menu\nSala: " + g_room + "\n" + g_status;
		float fs = 17.0f * scale;
		ImVec2 size = SizedTextSize(info.c_str(), fs);
		fg->AddRectFilled(ImVec2(8, 8), ImVec2(24 + size.x, 24 + size.y), IM_COL32(0, 0, 0, 150), 6.0f);
		fg->AddText(ImGui::GetFont(), fs, ImVec2(16, 16), IM_COL32(255, 230, 0, 255), info.c_str());
	}

	// Boton "Online LAN" encima de "Juego Local": icono arriba y texto abajo, como los del juego
	if (g_room == "rm_course_world" && OnlineShown() && !g_menuOpen)
	{
		ImVec2 a(bw * 0.1378f, bh * 0.686f), b(bw * 0.4725f, bh * 0.853f);
		bool hover = io.MousePos.x >= a.x && io.MousePos.x <= b.x && io.MousePos.y >= a.y && io.MousePos.y <= b.y;
		float h = b.y - a.y, cx = (a.x + b.x) * 0.5f;
		fg->AddRectFilled(ImVec2(a.x, a.y + 4 * scale), ImVec2(b.x, b.y + 4 * scale), IM_COL32(120, 70, 10, 255), 6.0f * scale);
		fg->AddRectFilled(a, b, hover ? IM_COL32(246, 160, 50, 255) : IM_COL32(228, 140, 30, 255), 6.0f * scale);
		DrawWifiIcon(fg, ImVec2(cx, a.y + h * 0.56f), 30.0f * scale, IM_COL32(255, 255, 255, 255));
		const char* label = "Online LAN";
		float fs = 26.0f * scale;
		ImVec2 ts = SizedTextSize(label, fs);
		fg->AddText(ImGui::GetFont(), fs, ImVec2(cx - ts.x * 0.5f, a.y + h * 0.66f), IM_COL32(255, 255, 255, 255), label);
		if (g_role != 0) // punto verde: ya estas en una sala
		{
			fg->AddCircleFilled(ImVec2(b.x - 20 * scale, a.y + 20 * scale), 9.0f * scale, IM_COL32(70, 220, 110, 255));
			fg->AddCircle(ImVec2(b.x - 20 * scale, a.y + 20 * scale), 9.0f * scale, IM_COL32(255, 255, 255, 255), 0, 2.0f * scale);
		}
		if (hover)
		{
			wantCursor = true;
		}
	}

	// Otros jugadores: solo el nombre, el sprite lo dibuja el propio juego
	if (g_role != 0 && g_cam.ok && g_cam.w > 0 && g_cam.h > 0)
	{
		float kx = bw / (float)g_cam.w, ky = bh / (float)g_cam.h;
		float k = kx < ky ? kx : ky;
		float ox = (bw - (float)g_cam.w * k) * 0.5f, oy = (bh - (float)g_cam.h * k) * 0.5f;
		ULONGLONG now = GetTickCount64();
		for (auto& item : g_ghosts)
		{
			const Ghost& ghost = item.second;
			if (item.first == g_myId || ghost.room != g_room || now - ghost.time > 3000)
				continue;
			auto found = g_players.find(item.first);
			std::string name = found != g_players.end() ? found->second : "?";
			float fs = 18.0f * scale;
			ImVec2 ts = SizedTextSize(name.c_str(), fs);
			float sx = ox + (float)(ghost.x - g_cam.x) * k;
			float sy = oy + (float)(ghost.y - g_cam.y) * k - 34.0f * k;
			fg->AddRectFilled(ImVec2(sx - ts.x * 0.5f - 6, sy - 2), ImVec2(sx + ts.x * 0.5f + 6, sy + ts.y + 2), IM_COL32(0, 0, 0, 150), 6.0f);
			fg->AddText(ImGui::GetFont(), fs, ImVec2(sx - ts.x * 0.5f, sy), kPlayerColors[item.first % 8], name.c_str());
		}
	}

	// Mensajes del chat
	if (g_role != 0 && !g_chat.empty())
	{
		ULONGLONG now = GetTickCount64();
		float fs = 20.0f * scale;
		float y = bh * (g_chatOpen ? 0.84f : 0.94f);
		int shown = 0;
		for (int i = (int)g_chat.size() - 1; i >= 0 && shown < 7; i--)
		{
			if (!g_chatOpen && now - g_chat[i].second > 12000)
				break;
			ImVec2 ts = SizedTextSize(g_chat[i].first.c_str(), fs);
			y -= ts.y + 6;
			fg->AddRectFilled(ImVec2(8, y - 3), ImVec2(20 + ts.x, y + ts.y + 3), IM_COL32(8, 18, 44, 200), 8.0f);
			fg->AddText(ImGui::GetFont(), fs, ImVec2(14, y), IM_COL32(255, 255, 255, 255), g_chat[i].first.c_str());
			shown++;
		}
	}

	// Modo carrera: espera, cuenta atras, cronometro y ganador
	if (g_role != 0)
	{
		ULONGLONG now = GetTickCount64();
		if (g_raceMode && g_room == "rm_guardabot_play")
		{
			ImVec2 mid(bw * 0.5f, bh * 0.38f);
			if (g_raceLoading || g_racePhase == RACE_WAITING)
				BigText(fg, "Esperando a los demas jugadores...", 34.0f * scale, mid, IM_COL32(255, 255, 255, 255), scale);
			else if (g_racePhase == RACE_COUNTDOWN && g_raceGoAt > now)
			{
				std::string number = std::to_string((int)((g_raceGoAt - now + 999) / 1000));
				BigText(fg, number.c_str(), 190.0f * scale, mid, IM_COL32(255, 220, 40, 255), scale);
			}
			if (now < g_raceGoFlashUntil)
				BigText(fg, "YA!", 170.0f * scale, mid, IM_COL32(90, 235, 120, 255), scale);
			char timer[64] = "";
			if (g_racePhase == RACE_RUNNING)
				snprintf(timer, sizeof(timer), "Carrera: %.1f s", (double)(now - g_raceStartedAt) / 1000.0);
			else if (g_racePhase == RACE_DONE)
				snprintf(timer, sizeof(timer), "Llegaste en %.2f s", g_raceFinalMs / 1000.0);
			if (timer[0])
				BigText(fg, timer, 26.0f * scale, ImVec2(bw * 0.5f, bh * 0.07f), IM_COL32(255, 255, 255, 255), scale * 0.6f);
		}
		if (now < g_raceBannerUntil && !g_raceBanner.empty())
			BigText(fg, g_raceBanner.c_str(), 54.0f * scale, ImVec2(bw * 0.5f, bh * 0.2f), IM_COL32(255, 220, 40, 255), scale);
	}

	// Caja de escribir el chat (T o F6)
	if (g_chatOpen)
	{
		ImGui::SetNextWindowPos(ImVec2(bw * 0.01f, bh * 0.98f), ImGuiCond_Always, ImVec2(0.0f, 1.0f));
		ImGui::SetNextWindowSize(ImVec2(bw * 0.6f, 0.0f), ImGuiCond_Always);
		ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(14 * scale, 12 * scale));
		ImGui::Begin("##chat", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);
		if (g_focusChat || !ImGui::IsAnyItemActive())
		{
			ImGui::SetKeyboardFocusHere();
			g_focusChat = false;
		}
		ImGui::SetNextItemWidth(-1);
		if (ImGui::InputText("##msg", g_chatBuf, sizeof(g_chatBuf), ImGuiInputTextFlags_EnterReturnsTrue))
		{
			std::string message = Clean(g_chatBuf, 180);
			if (!message.empty())
				SendChat(message);
			g_chatBuf[0] = 0;
			g_chatOpen = false;
		}
		ImGui::End();
		ImGui::PopStyleVar();
	}

	// Menu online (pantalla completa)
	if (g_menuOpen)
		DrawMenu(scale);

	// Cursor propio, siempre encima de todo
	if (wantCursor)
		DrawGameCursor(ImGui::GetForegroundDrawList(), io.MousePos, scale);
}

// Mira tres pixeles dentro del boton "Juego Local" del juego. Si tiene su color marron de siempre,
// esta a la vista; si lo tapa un menu o esta oscurecido, el color cambia y ocultamos nuestro boton.
static void SampleButtonPixels(ID3D11Device* device, ID3D11DeviceContext* context, ID3D11Texture2D* buffer, const D3D11_TEXTURE2D_DESC& desc)
{
	static ID3D11Texture2D* staging = nullptr;
	static DXGI_FORMAT stagingFormat = DXGI_FORMAT_UNKNOWN;
	bool bgra = desc.Format == DXGI_FORMAT_B8G8R8A8_UNORM || desc.Format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
	bool rgba = desc.Format == DXGI_FORMAT_R8G8B8A8_UNORM || desc.Format == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
	if ((!bgra && !rgba) || desc.SampleDesc.Count != 1)
	{
		g_pixelBroken = true; // no se puede mirar: se usa solo la espera de tiempo
		return;
	}
	if (!staging || stagingFormat != desc.Format)
	{
		if (staging)
		{
			staging->Release();
			staging = nullptr;
		}
		D3D11_TEXTURE2D_DESC sd{};
		sd.Width = 3;
		sd.Height = 1;
		sd.MipLevels = 1;
		sd.ArraySize = 1;
		sd.Format = desc.Format;
		sd.SampleDesc.Count = 1;
		sd.Usage = D3D11_USAGE_STAGING;
		sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
		if (FAILED(device->CreateTexture2D(&sd, nullptr, &staging)))
		{
			g_pixelBroken = true;
			return;
		}
		stagingFormat = desc.Format;
	}
	const float u = (float)desc.Height / 648.0f, margin = 14.0f * u;
	const float ax = desc.Width * 0.1378f, ay = desc.Height * 0.686f, bx = desc.Width * 0.4725f, by = desc.Height * 0.853f;
	const float points[3][2] = { { ax + margin, ay + margin }, { bx - margin, ay + margin }, { ax + margin, by - margin } };
	for (int i = 0; i < 3; i++)
	{
		D3D11_BOX box{ (UINT)points[i][0], (UINT)points[i][1], 0, (UINT)points[i][0] + 1, (UINT)points[i][1] + 1, 1 };
		context->CopySubresourceRegion(staging, 0, (UINT)i, 0, 0, buffer, 0, &box);
	}
	D3D11_MAPPED_SUBRESOURCE mapped{};
	if (FAILED(context->Map(staging, 0, D3D11_MAP_READ, 0, &mapped)))
	{
		g_pixelBroken = true;
		return;
	}
	const unsigned char* data = (const unsigned char*)mapped.pData;
	bool ok = true;
	for (int i = 0; i < 3; i++)
	{
		int r = bgra ? data[i * 4 + 2] : data[i * 4], g = data[i * 4 + 1], b = bgra ? data[i * 4] : data[i * 4 + 2];
		ok = ok && abs(r - 133) <= 8 && abs(g - 85) <= 8 && abs(b - 17) <= 8;
	}
	context->Unmap(staging, 0);
	g_pixelOk = ok;
}

static void Draw(IDXGISwapChain* swap)
{
	static ID3D11Device* device = nullptr;
	static ID3D11DeviceContext* context = nullptr;
	static bool wasCapture = false;
	static std::chrono::steady_clock::time_point last = std::chrono::steady_clock::now();
	if (!device)
	{
		if (FAILED(swap->GetDevice(__uuidof(ID3D11Device), reinterpret_cast<void**>(&device))))
			return;
		device->GetImmediateContext(&context);
		ImGui::CreateContext();
		ImGuiIO& startIo = ImGui::GetIO();
		startIo.IniFilename = nullptr;
		// Fuente del juego si esta; si no, una de Windows
		ImFontConfig fontConfig;
		fontConfig.OversampleH = 1;
		fontConfig.OversampleV = 1;
		ImFont* font = startIo.Fonts->AddFontFromFileTTF("font_as.ttf", 24.0f, &fontConfig, startIo.Fonts->GetGlyphRangesDefault());
		if (!font)
			font = startIo.Fonts->AddFontFromFileTTF("C:\\Windows\\Fonts\\segoeui.ttf", 24.0f, nullptr, startIo.Fonts->GetGlyphRangesDefault());
		if (!font)
			startIo.Fonts->AddFontDefault();
		ImGui_ImplDX11_Init(device, context);

		DXGI_SWAP_CHAIN_DESC swapDesc{};
		swap->GetDesc(&swapDesc);
		g_hwnd = swapDesc.OutputWindow;
		if (g_hwnd)
			g_oldProc = (WNDPROC)SetWindowLongPtrW(g_hwnd, GWLP_WNDPROC, (LONG_PTR)HookWndProc);
	}

	ID3D11Texture2D* buffer = nullptr;
	if (FAILED(swap->GetBuffer(0, __uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&buffer))))
		return;
	D3D11_TEXTURE2D_DESC desc{};
	buffer->GetDesc(&desc);
	if (g_room == "rm_course_world" && g_onlineReady && !g_menuOpen && !g_pixelBroken)
	{
		static unsigned sampleCounter = 0;
		if (sampleCounter++ % 2 == 0)
			SampleButtonPixels(device, context, buffer, desc);
	}
	ID3D11RenderTargetView* target = nullptr;
	HRESULT result = device->CreateRenderTargetView(buffer, nullptr, &target);
	buffer->Release();
	if (FAILED(result))
		return;

	g_bw = (float)desc.Width;
	g_bh = (float)desc.Height;
	ImGuiIO& io = ImGui::GetIO();
	io.DisplaySize = ImVec2(g_bw, g_bh);
	auto now = std::chrono::steady_clock::now();
	float delta = std::chrono::duration<float>(now - last).count();
	last = now;
	io.DeltaTime = (delta > 0.0f && delta < 0.5f) ? delta : 1.0f / 60.0f;

	// Al abrir o cerrar menu/chat se sueltan todas las teclas para que no se queden "pegadas"
	bool capture = g_menuOpen || g_chatOpen;
	if (capture != wasCapture)
	{
		io.ClearInputKeys();
		wasCapture = capture;
	}

	POINT cursor;
	RECT client;
	if (g_hwnd && GetCursorPos(&cursor) && ScreenToClient(g_hwnd, &cursor) && GetClientRect(g_hwnd, &client) && client.right > 0 && client.bottom > 0)
		io.AddMousePosEvent((float)cursor.x * g_bw / (float)client.right, (float)cursor.y * g_bh / (float)client.bottom);

	ImGui_ImplDX11_NewFrame();
	ImGui::NewFrame();
	DrawUI();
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

// ======================= LOGICA POR FOTOGRAMA =======================
static bool IsPlayRoom()
{
	return g_room == "rm_guardabot_play" || g_room == "rm_DSM_game";
}

static void SendPosition()
{
	if (g_role == 0 || !IsPlayRoom())
		return;
	// Al morir el juego usa otro objeto para la animacion; si existe, se manda ese en vez de Mario
	RValue object = Call("asset_get_index", { RValue("obj_deadmario") });
	bool dead = object.ToInt32() >= 0 && Call("instance_number", { object }).ToInt32() > 0;
	if (!dead)
	{
		object = Call("asset_get_index", { RValue("obj_mario") });
		if (Call("instance_number", { object }).ToInt32() < 1)
			return;
	}
	RValue id = Call("instance_find", { object, RValue(0) });
	static bool loggedDeath = false;
	if (dead && !loggedDeath)
	{
		loggedDeath = true;
		Log("---- animacion de muerte detectada ----");
		Dump("obj_deadmario");
	}
	double x = Call("variable_instance_get", { id, RValue("x") }).ToDouble();
	double y = Call("variable_instance_get", { id, RValue("y") }).ToDouble();
	double xs = Call("variable_instance_get", { id, RValue("image_xscale") }).ToDouble();
	double ys = Call("variable_instance_get", { id, RValue("image_yscale") }).ToDouble();
	double image = Call("variable_instance_get", { id, RValue("image_index") }).ToDouble();
	double bl = Call("variable_instance_get", { id, RValue("bbox_left") }).ToDouble();
	double br = Call("variable_instance_get", { id, RValue("bbox_right") }).ToDouble();
	double bt = Call("variable_instance_get", { id, RValue("bbox_top") }).ToDouble();
	double bb = Call("variable_instance_get", { id, RValue("bbox_bottom") }).ToDouble();
	if (dead)
		bl = br = bt = bb = 0; // un jugador muerto no choca ni sirve de plataforma
	std::string sprite = Call("sprite_get_name", { Call("variable_instance_get", { id, RValue("sprite_index") }) }).ToString();
	std::string data = g_room + "\t" + Num(x) + "\t" + Num(y) + "\t" + Num(xs) + "\t" + Num(ys) + "\t" + sprite + "\t" + Num(image) +
		"\t" + Num(bl) + "\t" + Num(br) + "\t" + Num(bt) + "\t" + Num(bb);
	if (g_role == 1)
		Broadcast(MSG_POS, "0\t" + data);
	else
		SendTo(0, MSG_POS, data);
}

// Los otros jugadores se dibujan como sprites reales en una capa del propio juego
static std::string g_elementsRoom;
static const char* kGhostLayer = "smmwe_online_ghosts";

static void UpdateGhosts()
{
	if (!IsPlayRoom())
	{
		g_elements.clear();
		return;
	}
	if (g_elementsRoom != g_room)
	{
		g_elements.clear(); // al cambiar de sala la capa desaparece
		g_elementsRoom = g_room;
	}
	ULONGLONG now = GetTickCount64();
	for (auto& item : g_ghosts)
	{
		int id = item.first;
		Ghost& ghost = item.second;
		bool visible = id != g_myId && ghost.room == g_room && now - ghost.time < 3000;
		auto found = g_elements.find(id);
		bool layerOk = Call("layer_exists", { RValue(kGhostLayer) }).ToBoolean();
		if (found != g_elements.end() && (!layerOk ||
			!Call("layer_sprite_exists", { RValue(kGhostLayer), found->second }).ToBoolean()))
		{
			g_elements.erase(found);
			found = g_elements.end();
		}
		if (!visible)
		{
			if (found != g_elements.end())
			{
				Call("layer_sprite_destroy", { found->second });
				g_elements.erase(found);
			}
			continue;
		}
		RValue sprite = Call("asset_get_index", { RValue(ghost.sprite) });
		if (sprite.ToInt32() < 0)
			continue;
		if (found == g_elements.end())
		{
			if (!layerOk)
			{
				double depth = 0;
				RValue object = Call("asset_get_index", { RValue("obj_mario") });
				if (Call("instance_number", { object }).ToInt32() > 0)
					depth = Call("variable_instance_get", { Call("instance_find", { object, RValue(0) }), RValue("depth") }).ToDouble();
				Call("layer_create", { RValue(depth), RValue(kGhostLayer) });
			}
			RValue element = Call("layer_sprite_create", { RValue(kGhostLayer), RValue(ghost.x), RValue(ghost.y), sprite });
			Call("layer_sprite_speed", { element, RValue(0.0) });
			Call("layer_sprite_alpha", { element, RValue(1.0) });
			g_elements[id] = element;
			ghost.appliedSprite = ghost.sprite;
			found = g_elements.find(id);
		}
		RValue element = found->second;
		if (ghost.appliedSprite != ghost.sprite)
		{
			Call("layer_sprite_change", { element, sprite });
			Call("layer_sprite_speed", { element, RValue(0.0) });
			ghost.appliedSprite = ghost.sprite;
		}
		Call("layer_sprite_x", { element, RValue(ghost.x) });
		Call("layer_sprite_y", { element, RValue(ghost.y) });
		Call("layer_sprite_xscale", { element, RValue(ghost.xs) });
		Call("layer_sprite_yscale", { element, RValue(ghost.ys) });
		Call("layer_sprite_index", { element, RValue(ghost.image) });
	}
}

// Colision simple: si tu Mario se mete dentro de otro jugador, se te saca hacia el lado por donde viniste
static void ApplyCollision()
{
	if (g_role == 0 || !g_collision || !IsPlayRoom())
		return;
	RValue object = Call("asset_get_index", { RValue("obj_mario") });
	if (Call("instance_number", { object }).ToInt32() < 1)
		return;
	RValue id = Call("instance_find", { object, RValue(0) });
	double x = Call("variable_instance_get", { id, RValue("x") }).ToDouble();
	double left = Call("variable_instance_get", { id, RValue("bbox_left") }).ToDouble();
	double right = Call("variable_instance_get", { id, RValue("bbox_right") }).ToDouble();
	double top = Call("variable_instance_get", { id, RValue("bbox_top") }).ToDouble();
	double bottom = Call("variable_instance_get", { id, RValue("bbox_bottom") }).ToDouble();
	ULONGLONG now = GetTickCount64();
	bool moved = false;
	for (auto& item : g_ghosts)
	{
		const Ghost& ghost = item.second;
		if (item.first == g_myId || ghost.room != g_room || now - ghost.time > 500)
			continue;
		double overlapX = (right < ghost.right ? right : ghost.right) - (left > ghost.left ? left : ghost.left);
		double overlapY = (bottom < ghost.bottom ? bottom : ghost.bottom) - (top > ghost.top ? top : ghost.top);
		// Si solo se tocan los pies con la cabeza del otro, no se bloquea de lado
		if (overlapX <= 0 || overlapY <= 6)
			continue;
		double push = ((left + right) * 0.5 < (ghost.left + ghost.right) * 0.5) ? -overlapX : overlapX;
		x += push;
		left += push;
		right += push;
		moved = true;
	}
	if (moved)
		Call("variable_instance_set", { id, RValue("x"), RValue(x) });
}

// Con la colision activada, cada jugador remoto lleva encima una plataforma invisible del juego,
// asi tu Mario puede pararse y saltar sobre el con la fisica normal.
static std::map<int, RValue> g_platforms;
static std::string g_platformsRoom;

static double InstanceValue(const RValue& inst, const char* name)
{
	return Call("variable_instance_get", { inst, RValue(name) }).ToDouble();
}

static void DestroyPlatforms()
{
	for (auto& item : g_platforms)
		if (Call("instance_exists", { item.second }).ToBoolean())
			Call("instance_destroy", { item.second });
	g_platforms.clear();
}

static void UpdatePlatforms()
{
	if (g_role == 0 || !g_collision || !IsPlayRoom())
	{
		if (!g_platforms.empty())
		{
			if (g_room == g_platformsRoom)
				DestroyPlatforms();
			else
				g_platforms.clear();
		}
		return;
	}
	if (g_platformsRoom != g_room)
	{
		g_platforms.clear(); // al cambiar de sala se destruyen solas
		g_platformsRoom = g_room;
	}
	RValue object = Call("asset_get_index", { RValue(g_platformObject) });
	if (object.ToInt32() < 0)
	{
		g_status = "No existe el objeto " + g_platformObject + " (cambialo en smmwe_online.cfg)";
		return;
	}
	ULONGLONG now = GetTickCount64();
	for (auto& item : g_ghosts)
	{
		int id = item.first;
		const Ghost& ghost = item.second;
		bool visible = id != g_myId && ghost.room == g_room && now - ghost.time < 500 && ghost.right > ghost.left;
		auto found = g_platforms.find(id);
		if (found != g_platforms.end() && !Call("instance_exists", { found->second }).ToBoolean())
		{
			g_platforms.erase(found);
			found = g_platforms.end();
		}
		if (!visible)
		{
			if (found != g_platforms.end())
			{
				Call("instance_destroy", { found->second });
				g_platforms.erase(found);
			}
			continue;
		}
		if (found == g_platforms.end())
		{
			RValue inst = Call("instance_create_depth", { RValue(ghost.left), RValue(ghost.top), RValue(0), object });
			Call("variable_instance_set", { inst, RValue("visible"), RValue(false) });
			g_platforms[id] = inst;
			found = g_platforms.find(id);
		}
		RValue inst = found->second;

		// Se estira la plataforma hasta el ancho del jugador y se deja delgada
		double width = InstanceValue(inst, "bbox_right") - InstanceValue(inst, "bbox_left") + 1;
		double wanted = ghost.right - ghost.left + 1;
		if (width > 0 && (width - wanted > 1 || wanted - width > 1))
			Call("variable_instance_set", { inst, RValue("image_xscale"), RValue(InstanceValue(inst, "image_xscale") * wanted / width) });
		double height = InstanceValue(inst, "bbox_bottom") - InstanceValue(inst, "bbox_top") + 1;
		if (height > 0 && (height - 6 > 1 || 6 - height > 1))
			Call("variable_instance_set", { inst, RValue("image_yscale"), RValue(InstanceValue(inst, "image_yscale") * 6 / height) });

		// Se coloca con su borde superior izquierdo sobre la caja del jugador
		double x = InstanceValue(inst, "x") + (ghost.left - InstanceValue(inst, "bbox_left"));
		double y = InstanceValue(inst, "y") + (ghost.top - InstanceValue(inst, "bbox_top"));
		Call("variable_instance_set", { inst, RValue("x"), RValue(x) });
		Call("variable_instance_set", { inst, RValue("y"), RValue(y) });
		Call("variable_instance_set", { inst, RValue("visible"), RValue(false) });
	}
}

// El boton "Online LAN" espera a que los botones grandes del juego terminen de aparecer
static void UpdateOnlineButton()
{
	static std::string lastSignature;
	static int stableFrames = 0;
	static bool logged = false;
	if (g_room != "rm_course_world")
	{
		g_onlineReady = false;
		stableFrames = 0;
		logged = false;
		return;
	}
	ULONGLONG elapsed = GetTickCount64() - g_roomEnteredAt;
	RValue object = Call("asset_get_index", { RValue("obj_nm_button_big") });
	int count = object.ToInt32() >= 0 ? Call("instance_number", { object }).ToInt32() : 0;
	std::string signature = std::to_string(count);
	for (int i = 0; i < count && i < 8; i++)
	{
		RValue inst = Call("instance_find", { object, RValue(i) });
		for (const char* name : { "x", "y", "image_xscale", "image_yscale", "image_alpha" })
			signature += "|" + Num(Call("variable_instance_get", { inst, RValue(name) }).ToDouble());
	}
	stableFrames = (signature == lastSignature) ? stableFrames + 1 : 0;
	lastSignature = signature;
	// Si los botones dejan de moverse, o si pasa mucho tiempo, se muestra
	g_onlineReady = elapsed > 1000 && (count == 0 || stableFrames >= 10 || elapsed > 4000);
	if (g_onlineReady && !logged)
	{
		logged = true;
		Log("Boton Online LAN visible: " + std::to_string(count) + " botones grandes, " + std::to_string(elapsed) + " ms");
	}
}

static int GoalCount()
{
	RValue object = Call("asset_get_index", { RValue("obj_player_goal_parent") });
	if (object.ToInt32() < 0)
		return 0;
	return Call("instance_number", { object }).ToInt32();
}

// Mientras se espera, Mario se queda quieto en su punto de salida
static void PinMario()
{
	RValue object = Call("asset_get_index", { RValue("obj_mario") });
	if (Call("instance_number", { object }).ToInt32() < 1)
		return;
	RValue id = Call("instance_find", { object, RValue(0) });
	if (!g_spawnSet)
	{
		g_spawnX = InstanceValue(id, "x");
		g_spawnY = InstanceValue(id, "y");
		g_spawnSet = true;
	}
	for (const char* name : { "hspeed", "vspeed", "x_speed" })
		Call("variable_instance_set", { id, RValue(name), RValue(0.0) });
	Call("variable_instance_set", { id, RValue("x"), RValue(g_spawnX) });
	Call("variable_instance_set", { id, RValue("y"), RValue(g_spawnY) });
}

static void UpdateRace()
{
	if (!g_raceMode || g_role == 0 || g_room != "rm_guardabot_play")
	{
		if (g_racePhase != RACE_NONE || g_raceLoading)
			RaceReset();
		return;
	}
	ULONGLONG now = GetTickCount64();
	switch (g_racePhase)
	{
	case RACE_WAITING:
		PinMario();
		if (g_role == 1)
			HostCheckRaceStart();
		else if (now - g_raceWaitStart > 25000)
			RaceStartCountdown(3000); // por si se pierde el aviso del anfitrion
		break;
	case RACE_COUNTDOWN:
		PinMario();
		if (now >= g_raceGoAt)
		{
			g_racePhase = RACE_RUNNING;
			g_raceStartedAt = now;
			g_raceGoFlashUntil = now + 900;
			g_raceBaseline = GoalCount(); // la meta cuenta solo si aparece algo nuevo
			Log("Carrera iniciada (objetos de meta al empezar: " + std::to_string(g_raceBaseline) + ")");
			Call("io_clear", {});
		}
		break;
	case RACE_RUNNING:
	{
		static unsigned tick = 0;
		if (!g_raceFinished && tick++ % 2 == 0 && GoalCount() > g_raceBaseline)
		{
			g_raceFinished = true;
			g_raceFinalMs = (int)(now - g_raceStartedAt);
			g_racePhase = RACE_DONE;
			Log("Meta alcanzada a los " + std::to_string(g_raceFinalMs) + " ms");
			if (g_role == 1)
				HostHandleFinish(0, g_raceFinalMs);
			else
				SendTo(0, MSG_FINISH, std::to_string(g_raceFinalMs));
		}
		break;
	}
	default:
		break;
	}
}

static void UpdateCamera()
{
	g_cam.ok = false;
	if (!IsPlayRoom())
		return;
	RValue cam = Call("view_get_camera", { RValue(0) });
	g_cam.w = Call("camera_get_view_width", { cam }).ToDouble();
	g_cam.h = Call("camera_get_view_height", { cam }).ToDouble();
	g_cam.x = Call("camera_get_view_x", { cam }).ToDouble();
	g_cam.y = Call("camera_get_view_y", { cam }).ToDouble();
	g_cam.ok = g_cam.w > 0 && g_cam.h > 0;
}

// Devuelve true una sola vez al pulsar la tecla, y solo si el juego tiene el foco
static bool KeyEdge(int vk, bool& was)
{
	bool down = (GetAsyncKeyState(vk) & 0x8000) != 0 && g_hwnd && GetForegroundWindow() == g_hwnd;
	bool edge = down && !was;
	was = down;
	return edge;
}

static void OnFrame(IDXGISwapChain* swap)
{
	// Se dibuja primero: asi la interfaz aparece aunque falle la lectura del juego
	Draw(swap);
	static std::string lastRoom;
	static bool wasF6 = false, wasF7 = false, wasF8 = false, wasF9 = false, wasF10 = false;
	static unsigned frame = 0;
	static int levelCountdown = 0;
	try
	{
		frame++;
		if (frame % 2 == 0)
		{
			std::string room = RoomName();
			if (room != lastRoom)
			{
				lastRoom = room;
				g_room = room;
				g_roomEnteredAt = GetTickCount64();
				g_onlineReady = false;
				g_pixelOk = false;
				Log("Sala: " + room);
				if (g_role != 0)
				{
					if (room == "rm_guardabot_play")
					{
						levelCountdown = 90;
						if (g_raceMode)
						{
							RaceReset();
							g_raceLoading = true;
						}
					}
					else if (g_role == 1)
						g_lastLevel.clear();
				}
			}
		}

		ProcessNet();

		if (g_menuOpen || g_chatOpen || RaceBlocked())
			Call("io_clear", {});

		if (levelCountdown > 0 && --levelCountdown == 0 && g_role != 0)
		{
			std::string snap = BuildSnapshot();
			if (!snap.empty())
			{
				bool received = GetTickCount64() < g_suppressUntil; // lo acabamos de recibir de otro
				if (g_role == 1)
				{
					g_lastLevel = snap;
					if (!received)
					{
						Broadcast(MSG_LEVEL, snap);
						AddChat("[Sistema] Nivel enviado a los jugadores");
					}
				}
				else if (g_anyPick && !received)
				{
					SendTo(0, MSG_SUBMIT, snap);
					AddChat("[Sistema] Nivel enviado a los demas");
				}
			}
			g_raceLoading = false;
			if (!snap.empty() && g_raceMode)
				RaceBegin();
		}

		// Cada segundo se avisa en que nivel estamos (para el boton "Ir")
		if (g_role != 0 && frame % 60 == 0)
		{
			std::string levelId, levelName;
			if (g_room == "rm_guardabot_play")
			{
				levelId = Clean(Text(Call("variable_global_get", { RValue("level_id") })), 24);
				levelName = Clean(Text(Call("variable_global_get", { RValue("level_name") })), 40);
				if (levelId == "0")
					levelId.clear();
			}
			g_playerLevel[g_myId] = PlayerLevel{ levelId, levelName };
			std::string data = levelId + "\t" + levelName;
			if (g_role == 1)
				Broadcast(MSG_STATUS, "0\t" + data);
			else
				SendTo(0, MSG_STATUS, data);
		}

		UpdatePlatforms();
		UpdateOnlineButton();
		UpdateRace();
		if (g_role != 0)
		{
			if (frame % 3 == 0)
				SendPosition();
			ApplyCollision();
			UpdateCamera();
			UpdateGhosts();
		}

		if (KeyEdge(VK_F7, wasF7) && !g_chatOpen)
			g_menuOpen = !g_menuOpen;
		if (KeyEdge(VK_F6, wasF6) && g_role != 0 && !g_menuOpen)
		{
			g_chatOpen = true;
			g_focusChat = true;
		}
		if (KeyEdge(VK_F10, wasF10))
			g_status = SaveLevel();
		if (KeyEdge(VK_F8, wasF8))
			g_status = LoadLevel();
		if (KeyEdge(VK_F9, wasF9))
		{
			Log("---- F9 en " + g_room + " ----");
			DumpGlobals();
			DumpInstances();
			for (const char* name : { "obj_mario", "obj_nivelesmundiales", "obj_nm_control",
				"obj_levelmanager", "obj_load_level", "obj_persistent", "obj_DSM_control", "obj_deadmario" })
				Dump(name);
			Log("---- fin ----");
			g_status = "Datos guardados en smmwe_online_log.txt";
		}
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
	(void)ModulePath;
	g_yytk = YYTK::GetInterface();
	if (!g_yytk)
		return AURIE_MODULE_DEPENDENCY_NOT_RESOLVED;
	Log("Mod cargado (fase 2)");

	WSADATA wsa;
	WSAStartup(MAKEWORD(2, 2), &wsa);
	LoadConfig();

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

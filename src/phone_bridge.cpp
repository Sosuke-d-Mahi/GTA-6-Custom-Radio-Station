// phone_bridge.cpp  --  Localhost HTTP bridge (127.0.0.1:47619) for the in-game phone app.
#include "phone_bridge.hpp"
#include "youtube.hpp"

#include <winsock2.h>
#include <ws2tcpip.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace fm {
namespace {

LogFn g_log = nullptr;
std::atomic<bool> g_quit{false};
std::atomic<SOCKET> g_listen{INVALID_SOCKET};
std::atomic<int> g_search_inflight{0};
std::thread g_thread;
bool g_wsa_ok = false;

std::mutex g_mu;
std::string g_state_json = "{}";
std::string g_stations_json = "[]";
std::vector<PhoneCmd> g_cmds;

#define L(...) do { if (g_log) g_log(__VA_ARGS__); } while (0)

int hex_val(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

std::string url_decode(const std::string& in)
{
    std::string out;
    out.reserve(in.size());
    for (size_t i = 0; i < in.size(); ++i) {
        if (in[i] == '+') {
            out += ' ';
        } else if (in[i] == '%' && i + 2 < in.size()) {
            const int hi = hex_val(in[i + 1]);
            const int lo = hex_val(in[i + 2]);
            if (hi >= 0 && lo >= 0) {
                out += static_cast<char>((hi << 4) | lo);
                i += 2;
            } else {
                out += in[i];
            }
        } else {
            out += in[i];
        }
    }
    return out;
}

std::string query_param(const std::string& query, const char* key)
{
    const std::string k = std::string(key) + "=";
    size_t pos = 0;
    while (pos < query.size()) {
        const size_t amp = query.find('&', pos);
        const std::string part = query.substr(pos, amp == std::string::npos ? std::string::npos : amp - pos);
        if (part.rfind(k, 0) == 0) return url_decode(part.substr(k.size()));
        if (amp == std::string::npos) break;
        pos = amp + 1;
    }
    return {};
}

bool valid_yt_id(const std::string& id)
{
    if (id.size() != 11) return false;
    for (char c : id) {
        if (!std::isalnum(static_cast<unsigned char>(c)) && c != '_' && c != '-') return false;
    }
    return true;
}

std::string sanitize_query(std::string q)
{
    std::string out;
    out.reserve(std::min<size_t>(q.size(), 160));
    for (unsigned char c : q) {
        if (out.size() >= 160) break;
        if (c < 0x20 || c == 0x7F || c == '"') continue;
        out += static_cast<char>(c);
    }
    while (!out.empty() && out.back() == ' ') out.pop_back();
    size_t start = 0;
    while (start < out.size() && out[start] == ' ') ++start;
    return out.substr(start);
}

void send_all(SOCKET s, const std::string& data)
{
    size_t off = 0;
    while (off < data.size()) {
        const int n = send(s, data.data() + off, static_cast<int>(data.size() - off), 0);
        if (n <= 0) break;
        off += static_cast<size_t>(n);
    }
}

void send_http(SOCKET s, int code, const char* status, const std::string& body)
{
    char hdr[320];
    const int n = std::snprintf(
        hdr, sizeof hdr,
        "HTTP/1.1 %d %s\r\n"
        "Content-Type: application/json; charset=utf-8\r\n"
        "Content-Length: %zu\r\n"
        "Access-Control-Allow-Origin: *\r\n"
        "Access-Control-Allow-Methods: GET, POST, OPTIONS\r\n"
        "Cache-Control: no-store\r\n"
        "Connection: close\r\n\r\n",
        code, status, body.size());
    if (n > 0) send_all(s, std::string(hdr, static_cast<size_t>(n)) + body);
}

void push_cmd(PhoneCmd cmd)
{
    std::lock_guard<std::mutex> lk(g_mu);
    if (g_cmds.size() < 32) g_cmds.push_back(std::move(cmd));
}

void handle_search_client(SOCKET client, std::string q)
{
    struct Guard {
        ~Guard() { g_search_inflight.fetch_sub(1); }
    } guard;

    const auto tracks = yt_search(q, 8);
    std::string body = "[";
    for (size_t i = 0; i < tracks.size(); ++i) {
        const auto& t = tracks[i];
        if (i) body += ',';
        body += "{\"id\":\"" + phone_json_escape(t.id) +
                "\",\"title\":\"" + phone_json_escape(t.title) +
                "\",\"artist\":\"" + phone_json_escape(t.artist) +
                "\",\"dur\":" + std::to_string(static_cast<int>(t.duration)) +
                ",\"thumb\":\"https://i.ytimg.com/vi/" + phone_json_escape(t.id) + "/mqdefault.jpg\"}";
    }
    body += ']';
    send_http(client, 200, "OK", body);
    closesocket(client);
}

void handle_client(SOCKET client)
{
    DWORD rcv_to = 2000;
    setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&rcv_to), sizeof rcv_to);
    char buf[4096];
    const int got = recv(client, buf, sizeof buf - 1, 0);
    if (got <= 0) { closesocket(client); return; }
    buf[got] = '\0';

    std::string req(buf, static_cast<size_t>(got));
    const size_t line_end = req.find("\r\n");
    const std::string line = req.substr(0, line_end);
    const size_t sp1 = line.find(' ');
    const size_t sp2 = sp1 == std::string::npos ? std::string::npos : line.find(' ', sp1 + 1);
    if (sp1 == std::string::npos || sp2 == std::string::npos) {
        send_http(client, 400, "Bad Request", "{\"error\":\"bad request\"}");
        closesocket(client);
        return;
    }

    const std::string method = line.substr(0, sp1);
    const std::string target = line.substr(sp1 + 1, sp2 - sp1 - 1);
    if (method == "OPTIONS") {
        send_http(client, 200, "OK", "{}");
        closesocket(client);
        return;
    }

    const size_t qmark = target.find('?');
    const std::string path = qmark == std::string::npos ? target : target.substr(0, qmark);
    const std::string query = qmark == std::string::npos ? std::string() : target.substr(qmark + 1);

    if (path == "/state") {
        std::string snap;
        { std::lock_guard<std::mutex> lk(g_mu); snap = g_state_json; }
        send_http(client, 200, "OK", snap);
    } else if (path == "/stations") {
        std::string snap;
        { std::lock_guard<std::mutex> lk(g_mu); snap = g_stations_json; }
        send_http(client, 200, "OK", snap);
    } else if (path == "/search") {
        const std::string q = sanitize_query(query_param(query, "q"));
        if (q.empty()) {
            send_http(client, 200, "OK", "[]");
        } else if (g_search_inflight.fetch_add(1) >= 2) {
            g_search_inflight.fetch_sub(1);
            send_http(client, 429, "Too Many Requests", "{\"error\":\"search busy\"}");
        } else {
            // Keep /state responsive while yt-dlp searches in the background.
            std::thread(handle_search_client, client, q).detach();
            return;
        }
    } else if (path == "/toggle") {
        push_cmd({"toggle"});
        send_http(client, 200, "OK", "{\"ok\":true}");
    } else if (path == "/next") {
        push_cmd({"next"});
        send_http(client, 200, "OK", "{\"ok\":true}");
    } else if (path == "/prev") {
        push_cmd({"prev"});
        send_http(client, 200, "OK", "{\"ok\":true}");
    } else if (path == "/shuffle") {
        push_cmd({"shuffle"});
        send_http(client, 200, "OK", "{\"ok\":true}");
    } else if (path == "/repeat") {
        push_cmd({"repeat"});
        send_http(client, 200, "OK", "{\"ok\":true}");
    } else if (path == "/volume") {
        PhoneCmd c;
        c.type = "volume";
        const std::string abs_v = query_param(query, "v");
        if (!abs_v.empty()) {
            c.absolute = true;
            c.value = std::clamp(std::atoi(abs_v.c_str()), 0, 100);
        } else {
            c.value = std::clamp(std::atoi(query_param(query, "d").c_str()), -100, 100);
        }
        push_cmd(std::move(c));
        send_http(client, 200, "OK", "{\"ok\":true}");
    } else if (path == "/station") {
        PhoneCmd c;
        c.type = "station";
        c.value = std::atoi(query_param(query, "i").c_str());
        push_cmd(std::move(c));
        send_http(client, 200, "OK", "{\"ok\":true}");
    } else if (path == "/typing") {
        PhoneCmd c;
        c.type = "typing";
        c.value = std::atoi(query_param(query, "on").c_str()) ? 1 : 0;
        push_cmd(std::move(c));
        send_http(client, 200, "OK", "{\"ok\":true}");
    } else if (path == "/typing_clear") {
        push_cmd({"typing_clear"});
        send_http(client, 200, "OK", "{\"ok\":true}");
    } else if (path == "/play") {
        const std::string id = query_param(query, "id");
        if (!valid_yt_id(id)) {
            send_http(client, 400, "Bad Request", "{\"error\":\"invalid id\"}");
        } else {
            PhoneCmd c;
            c.type = "play";
            c.id = id;
            c.title = query_param(query, "title");
            c.artist = query_param(query, "artist");
            c.duration = std::atof(query_param(query, "dur").c_str());
            push_cmd(std::move(c));
            send_http(client, 200, "OK", "{\"ok\":true}");
        }
    } else {
        send_http(client, 404, "Not Found", "{\"error\":\"not found\"}");
    }
    closesocket(client);
}

void server_loop(int port)
{
    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET) { L("phone-bridge: socket() failed"); return; }

    int one = 1;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&one), sizeof one);

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(static_cast<u_short>(port));
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK); // 127.0.0.1 only

    if (bind(s, reinterpret_cast<const sockaddr*>(&addr), sizeof addr) == SOCKET_ERROR ||
        listen(s, 8) == SOCKET_ERROR) {
        L("phone-bridge: could not listen on 127.0.0.1:%d (err %d)", port, WSAGetLastError());
        closesocket(s);
        return;
    }

    g_listen = s;
    L("phone-bridge: listening on http://127.0.0.1:%d", port);

    while (!g_quit) {
        SOCKET client = accept(s, nullptr, nullptr);
        if (client == INVALID_SOCKET) {
            if (g_quit) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
            continue;
        }
        handle_client(client);
    }

    const SOCKET old = g_listen.exchange(INVALID_SOCKET);
    if (old != INVALID_SOCKET) closesocket(old);
}

} // namespace

std::string phone_json_escape(const std::string& s)
{
    std::string out;
    out.reserve(s.size() + 8);
    for (unsigned char c : s) {
        switch (c) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\b': out += "\\b"; break;
        case '\f': out += "\\f"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
            if (c < 0x20) {
                char buf[8];
                std::snprintf(buf, sizeof buf, "\\u%04x", c);
                out += buf;
            } else {
                out += static_cast<char>(c);
            }
        }
    }
    return out;
}

void phone_bridge_start(LogFn log, int port)
{
    if (g_thread.joinable()) return;
    g_log = log;
    g_quit = false;
    WSADATA wsa{};
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
        L("phone-bridge: WSAStartup failed");
        return;
    }
    g_wsa_ok = true;
    g_thread = std::thread(server_loop, port);
}

void phone_bridge_stop()
{
    g_quit = true;
    const SOCKET s = g_listen.exchange(INVALID_SOCKET);
    if (s != INVALID_SOCKET) closesocket(s);
    if (g_thread.joinable()) g_thread.join();
    // Wait briefly for any in-flight search threads to finish cleanly.
    for (int i = 0; i < 40 && g_search_inflight.load() > 0; ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    if (g_wsa_ok) { WSACleanup(); g_wsa_ok = false; }
    std::lock_guard<std::mutex> lk(g_mu);
    g_cmds.clear();
}

void phone_bridge_set_state(const std::string& json)
{
    std::lock_guard<std::mutex> lk(g_mu);
    g_state_json = json;
}

void phone_bridge_set_stations(const std::string& json)
{
    std::lock_guard<std::mutex> lk(g_mu);
    g_stations_json = json;
}

std::vector<PhoneCmd> phone_bridge_pop_cmds()
{
    std::vector<PhoneCmd> out;
    std::lock_guard<std::mutex> lk(g_mu);
    out.swap(g_cmds);
    return out;
}

} // namespace fm

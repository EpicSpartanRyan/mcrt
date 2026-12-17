#include "mcp/McpServer.h"

#include "convert/Process.h"

#include <httplib.h>

#include <chrono>
#include <cstdio>
#include <future>
#include <iostream>

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

#ifndef MCRT_VERSION
#define MCRT_VERSION "dev"
#endif

namespace mcrt {

namespace {

// Versiones del protocolo MCP que entiende este servidor (la primera es la preferida).
const char* kProtocolVersions[] = {"2025-11-25", "2025-06-18", "2025-03-26", "2024-11-05"};

json rpcResult(const json& id, json result) { return {{"jsonrpc", "2.0"}, {"id", id}, {"result", std::move(result)}}; }
json rpcError(const json& id, int code, const std::string& message) {
  return {{"jsonrpc", "2.0"}, {"id", id}, {"error", {{"code", code}, {"message", message}}}};
}

// Solo navegadores en la propia máquina (protección contra DNS rebinding, exigida por la spec).
bool isLocalHost(std::string host) {
  if (auto p = host.find("://"); p != std::string::npos) host = host.substr(p + 3);
  if (!host.empty() && host[0] == '[') {  // [::1]:puerto
    auto e = host.find(']');
    host = host.substr(1, e == std::string::npos ? std::string::npos : e - 1);
  } else if (auto c = host.find(':'); c != std::string::npos) {
    host = host.substr(0, c);
  }
  for (auto& ch : host) ch = char(std::tolower(static_cast<unsigned char>(ch)));
  return host == "127.0.0.1" || host == "localhost" || host == "::1";
}

}  // namespace

json mcpText(const std::string& text, bool isError) {
  return {{"content", json::array({{{"type", "text"}, {"text", text}}})}, {"isError", isError}};
}
json mcpJson(const json& value, bool isError) {
  json r = mcpText(value.dump(2), isError);
  if (value.is_object()) r["structuredContent"] = value;
  return r;
}
json mcpError(const std::string& text) { return mcpText(text, true); }

struct McpServer::Task {
  std::function<json()> fn;
  std::promise<json> promise;
};

McpServer::McpServer() = default;
McpServer::~McpServer() { stop(); }

void McpServer::addTool(McpTool tool) { tools_.push_back(std::move(tool)); }

std::string McpServer::url() const { return "http://127.0.0.1:" + std::to_string(port_) + "/mcp"; }

std::string McpServer::lastClient() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return lastClient_;
}

bool McpServer::start(int port, std::string& error) {
  stop();
  port_ = port;
  stopping_ = false;
  http_ = std::make_unique<httplib::Server>();
  auto& svr = *http_;
  svr.new_task_queue = [] { return new httplib::ThreadPool(4); };

  // Origin/Host fuera de localhost -> 403. Cabeceras CORS para inspectores web locales.
  auto guard = [](const httplib::Request& req, httplib::Response& res) {
    std::string origin = req.get_header_value("Origin");
    if ((!origin.empty() && origin != "null" && !isLocalHost(origin)) ||
        (req.has_header("Host") && !isLocalHost(req.get_header_value("Host")))) {
      res.status = 403;
      res.set_content("Forbidden: solo se aceptan conexiones locales", "text/plain");
      return false;
    }
    if (!origin.empty()) {
      res.set_header("Access-Control-Allow-Origin", origin);
      res.set_header("Access-Control-Allow-Methods", "POST, GET, DELETE, OPTIONS");
      res.set_header("Access-Control-Allow-Headers",
                     "Content-Type, Accept, Authorization, Mcp-Session-Id, MCP-Protocol-Version, Last-Event-ID");
      res.set_header("Access-Control-Expose-Headers", "Mcp-Session-Id");
    }
    return true;
  };

  svr.Options("/mcp", [guard](const httplib::Request& req, httplib::Response& res) {
    if (guard(req, res)) res.status = 204;
  });
  // Sin stream SSE del servidor ni sesiones: GET/DELETE -> 405 (permitido por la spec)
  auto notAllowed = [guard](const httplib::Request& req, httplib::Response& res) {
    if (!guard(req, res)) return;
    res.status = 405;
    res.set_header("Allow", "POST");
  };
  svr.Get("/mcp", notAllowed);
  svr.Delete("/mcp", notAllowed);
  svr.Post("/mcp", [this, guard](const httplib::Request& req, httplib::Response& res) {
    if (!guard(req, res)) return;
    ++requests_;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      std::string ua = req.get_header_value("User-Agent");
      if (!ua.empty()) lastClient_ = ua;
    }
    json msg = json::parse(req.body, nullptr, false);
    if (msg.is_discarded()) {
      res.status = 400;
      res.set_content(rpcError(nullptr, -32700, "Parse error").dump(), "application/json");
      return;
    }
    json out;
    if (msg.is_array()) {  // lotes (protocolo 2025-03-26)
      out = json::array();
      for (auto& m : msg)
        if (json r = handleMessage(m); !r.is_null()) out.push_back(std::move(r));
      if (out.empty()) out = nullptr;
    } else {
      out = handleMessage(msg);
    }
    if (out.is_null()) {
      res.status = 202;  // notificaciones y respuestas: aceptado, sin cuerpo
      return;
    }
    res.set_content(out.dump(-1, ' ', false, json::error_handler_t::replace), "application/json");
  });
  svr.Get("/", [guard](const httplib::Request& req, httplib::Response& res) {
    if (guard(req, res)) res.set_content("mcrt MCP server: POST JSON-RPC to /mcp\n", "text/plain");
  });

  if (!svr.bind_to_port("127.0.0.1", port)) {
    error = "No se pudo abrir el puerto " + std::to_string(port) + " (¿otra instancia de mcrt abierta?)";
    http_.reset();
    return false;
  }
  running_ = true;
  thread_ = std::thread([this] { http_->listen_after_bind(); });
  return true;
}

void McpServer::stop() {
  if (!http_) return;
  stopping_ = true;
  {
    // Las tareas pendientes se descartan: sus promesas rotas despiertan a los handlers
    std::lock_guard<std::mutex> lock(mutex_);
    queue_.clear();
  }
  http_->stop();
  if (thread_.joinable()) thread_.join();
  http_.reset();
  running_ = false;
}

void McpServer::pump() {
  std::deque<std::shared_ptr<Task>> tasks;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    tasks.swap(queue_);
  }
  for (auto& t : tasks) {
    try {
      t->promise.set_value(t->fn());
    } catch (...) {
      t->promise.set_exception(std::current_exception());
    }
  }
}

std::optional<json> McpServer::runOnMain(std::function<json()> fn, int timeoutMs) {
  if (stopping_) return std::nullopt;
  auto task = std::make_shared<Task>();
  task->fn = std::move(fn);
  std::future<json> fut = task->promise.get_future();
  {
    std::lock_guard<std::mutex> lock(mutex_);
    queue_.push_back(task);
  }
  task.reset();
  if (wake_) wake_();
  if (fut.wait_for(std::chrono::milliseconds(timeoutMs)) != std::future_status::ready) return std::nullopt;
  try {
    return fut.get();  // relanza la excepción de fn, si la hubo
  } catch (const std::future_error&) {
    return std::nullopt;  // servidor detenido
  }
}

json McpServer::handleMessage(const json& msg) {
  if (!msg.is_object() || !msg.contains("method")) return nullptr;  // respuestas del cliente: se ignoran
  const json id = msg.value("id", json());
  const bool notification = !msg.contains("id");
  const std::string method = msg.value("method", "");
  const json params = msg.value("params", json::object());
  if (notification) return nullptr;

  if (method == "initialize") {
    std::string wanted = params.value("protocolVersion", "");
    std::string chosen = kProtocolVersions[0];
    for (const char* v : kProtocolVersions)
      if (wanted == v) chosen = v;
    json result = {{"protocolVersion", chosen},
                   {"capabilities", {{"tools", {{"listChanged", false}}}}},
                   {"serverInfo", {{"name", "mcrt"}, {"title", "mcrt: Minecraft path tracer"}, {"version", MCRT_VERSION}}}};
    if (!instructions_.empty()) result["instructions"] = instructions_;
    return rpcResult(id, result);
  }
  if (method == "ping") return rpcResult(id, json::object());
  if (method == "tools/list") {
    json list = json::array();
    for (auto& t : tools_) {
      json j = {{"name", t.name}, {"title", t.title}, {"description", t.description}, {"inputSchema", t.inputSchema}};
      j["annotations"] = {{"title", t.title}, {"readOnlyHint", t.readOnly}, {"openWorldHint", false}};
      list.push_back(std::move(j));
    }
    return rpcResult(id, {{"tools", list}});
  }
  if (method == "tools/call") {
    std::string name = params.value("name", "");
    for (auto& t : tools_) {
      if (t.name != name) continue;
      json args = params.value("arguments", json::object());
      if (!args.is_object()) args = json::object();
      try {
        return rpcResult(id, t.handler(args));
      } catch (const std::exception& e) {
        return rpcResult(id, mcpError(std::string("Error: ") + e.what()));
      }
    }
    return rpcError(id, -32602, "Herramienta desconocida: " + name);
  }
  if (method == "resources/list") return rpcResult(id, {{"resources", json::array()}});
  if (method == "prompts/list") return rpcResult(id, {{"prompts", json::array()}});
  return rpcError(id, -32601, "Método no soportado: " + method);
}

// ---------------------------------------------------------------------------------------------
// Puente stdio: una línea JSON-RPC por mensaje (spec MCP stdio) <-> POST /mcp
int runMcpStdioBridge(int port) {
#ifdef _WIN32
  _setmode(_fileno(stdin), _O_BINARY);
  _setmode(_fileno(stdout), _O_BINARY);
#endif
  httplib::Client cli("127.0.0.1", port);
  cli.set_connection_timeout(2, 0);
  cli.set_read_timeout(1800, 0);  // export_png con wait puede tardar
  cli.set_write_timeout(30, 0);
  httplib::Headers headers = {{"Accept", "application/json, text/event-stream"}};
  bool launched = false;

  std::string line;
  while (std::getline(std::cin, line)) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    if (line.find_first_not_of(" \t") == std::string::npos) continue;

    auto res = cli.Post("/mcp", headers, line, "application/json");
    if (!res && !launched) {
      // La app no está abierta: se abre con el servidor en este puerto y se reintenta
      launched = true;
      std::fprintf(stderr, "[mcrt-mcp] abriendo mcrt...\n");
      spawnDetached({executablePath(), "--mcp-port", std::to_string(port)});
      for (int i = 0; i < 120 && !res; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
        res = cli.Post("/mcp", headers, line, "application/json");
      }
    }
    auto replyError = [&](const std::string& text) {
      json msg = json::parse(line, nullptr, false);
      std::fprintf(stderr, "[mcrt-mcp] %s\n", text.c_str());
      if (msg.is_object() && msg.contains("id") && msg.contains("method")) {
        std::string out = rpcError(msg["id"], -32000, text).dump();
        std::fwrite(out.data(), 1, out.size(), stdout);
        std::fputc('\n', stdout);
        std::fflush(stdout);
      }
    };
    if (!res) {
      replyError("mcrt no responde en el puerto " + std::to_string(port) +
                 ". Abre mcrt (con el servidor MCP activo en el botón IA) y reintenta.");
      continue;
    }
    if (res->status == 200 && !res->body.empty()) {
      std::string body = res->body;
      while (!body.empty() && (body.back() == '\n' || body.back() == '\r')) body.pop_back();
      std::fwrite(body.data(), 1, body.size(), stdout);
      std::fputc('\n', stdout);
      std::fflush(stdout);
    } else if (res->status != 202) {
      replyError("mcrt respondió HTTP " + std::to_string(res->status));
    }
  }
  return 0;
}

}  // namespace mcrt

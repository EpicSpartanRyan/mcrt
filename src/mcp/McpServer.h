#pragma once
// Servidor MCP (Model Context Protocol) embebido: JSON-RPC 2.0 sobre "Streamable HTTP" en
// http://127.0.0.1:<puerto>/mcp, solo en localhost. Las herramientas se ejecutan en hilos del
// servidor HTTP; todo lo que toque el estado de la app se encola al hilo principal (runOnMain).
#include <json.hpp>  // nlohmann/json (incluido con tinygltf)

#include <atomic>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace httplib { class Server; }

namespace mcrt {

using json = nlohmann::json;

constexpr int kDefaultMcpPort = 47800;

struct McpTool {
  std::string name, title, description;
  json        inputSchema;   // JSON Schema del objeto "arguments"
  bool        readOnly = false;
  // Devuelve un CallToolResult: {"content": [...], "isError": bool}. Puede lanzar excepciones.
  std::function<json(const json& args)> handler;
};

// Ayudas para construir resultados de herramientas
json mcpText(const std::string& text, bool isError = false);
json mcpJson(const json& value, bool isError = false);  // texto con el JSON indentado
json mcpError(const std::string& text);

class McpServer {
public:
  McpServer();
  ~McpServer();

  void addTool(McpTool tool);
  void setInstructions(std::string text) { instructions_ = std::move(text); }
  void setWakeCallback(std::function<void()> wake) { wake_ = std::move(wake); }

  bool start(int port, std::string& error);  // escucha en 127.0.0.1:port
  void stop();
  bool running() const { return running_; }
  bool stopping() const { return stopping_; }
  int  port() const { return port_; }
  std::string url() const;
  uint64_t    requestCount() const { return requests_; }
  std::string lastClient() const;

  // Hilo principal: ejecuta el trabajo encolado (llamar una vez por frame).
  void pump();
  // Desde un handler: ejecuta fn en el hilo principal y espera su resultado.
  // nullopt si la app no respondió a tiempo o el servidor se está deteniendo.
  std::optional<json> runOnMain(std::function<json()> fn, int timeoutMs = 20000);

private:
  json handleMessage(const json& msg);  // null = sin respuesta (notificación)
  json callTool(const json& params);

  std::vector<McpTool> tools_;
  std::string instructions_;
  std::function<void()> wake_;

  std::unique_ptr<httplib::Server> http_;
  std::thread thread_;
  std::atomic<bool> running_{false}, stopping_{false};
  std::atomic<uint64_t> requests_{0};
  int port_ = kDefaultMcpPort;

  mutable std::mutex mutex_;
  std::string lastClient_;
  struct Task;
  std::deque<std::shared_ptr<Task>> queue_;
};

// mcrt --mcp-stdio: puente stdio <-> HTTP para clientes MCP que solo lanzan procesos
// (Claude Desktop, Codex, LM Studio...). Si la app no está abierta, la abre.
int runMcpStdioBridge(int port);

}  // namespace mcrt

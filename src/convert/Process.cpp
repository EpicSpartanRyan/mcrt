#include "convert/Process.h"

#include <cstdio>
#include <filesystem>

#ifdef _WIN32
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace mcrt {

std::string executablePath() {
#ifdef _WIN32
  wchar_t buf[MAX_PATH];
  DWORD n = GetModuleFileNameW(nullptr, buf, MAX_PATH);
  return pathToUtf8(std::filesystem::path(std::wstring(buf, n)));
#else
  std::error_code ec;
  auto p = std::filesystem::read_symlink("/proc/self/exe", ec);
  return ec ? std::string() : p.string();
#endif
}

std::string executableDir() {
#ifdef _WIN32
  wchar_t buf[MAX_PATH];
  DWORD n = GetModuleFileNameW(nullptr, buf, MAX_PATH);
  return pathToUtf8(std::filesystem::path(std::wstring(buf, n)).parent_path());
#else
  std::error_code ec;
  auto p = std::filesystem::read_symlink("/proc/self/exe", ec);
  return ec ? std::filesystem::current_path().string() : p.parent_path().string();
#endif
}

#ifdef _WIN32
static std::wstring widen(const std::string& s) {
  if (s.empty()) return {};
  int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), nullptr, 0);
  std::wstring w(n, L'\0');
  MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), w.data(), n);
  return w;
}

static std::wstring quoteArg(const std::wstring& a) {
  if (!a.empty() && a.find_first_of(L" \t\"") == std::wstring::npos) return a;
  std::wstring q = L"\"";
  size_t bs = 0;
  for (wchar_t c : a) {
    if (c == L'\\') { ++bs; continue; }
    if (c == L'"') { q.append(bs * 2 + 1, L'\\'); bs = 0; q.push_back(c); continue; }
    q.append(bs, L'\\'); bs = 0; q.push_back(c);
  }
  q.append(bs * 2, L'\\');
  q.push_back(L'"');
  return q;
}

int runProcess(const std::vector<std::string>& args, std::string& output,
               const std::function<void(const std::string&)>& onLine) {
  std::wstring cmd;
  for (auto& a : args) cmd += (cmd.empty() ? L"" : L" ") + quoteArg(widen(a));
  SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
  HANDLE rd = nullptr, wr = nullptr;
  if (!CreatePipe(&rd, &wr, &sa, 0)) return -1;
  SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
  STARTUPINFOW si{sizeof(si)};
  si.dwFlags = STARTF_USESTDHANDLES;
  si.hStdOutput = wr;
  si.hStdError = wr;
  si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
  PROCESS_INFORMATION pi{};
  // PYTHONUTF8=1 / PYTHONIOENCODING: salida en UTF-8 aunque la consola sea cp1252
  SetEnvironmentVariableW(L"PYTHONIOENCODING", L"utf-8");
  BOOL ok = CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
  CloseHandle(wr);
  if (!ok) {
    CloseHandle(rd);
    output = "No se pudo lanzar: " + args[0] + " (¿está en el PATH?)";
    return -1;
  }
  char buf[4096];
  DWORD n;
  std::string line;
  while (ReadFile(rd, buf, sizeof(buf), &n, nullptr) && n > 0) {
    output.append(buf, n);
    for (DWORD i = 0; i < n; ++i) {
      if (buf[i] == '\n') { if (onLine) onLine(line); line.clear(); }
      else if (buf[i] != '\r') line.push_back(buf[i]);
    }
  }
  if (!line.empty() && onLine) onLine(line);
  WaitForSingleObject(pi.hProcess, INFINITE);
  DWORD code = 0;
  GetExitCodeProcess(pi.hProcess, &code);
  CloseHandle(pi.hProcess);
  CloseHandle(pi.hThread);
  CloseHandle(rd);
  return int(code);
}
#else
int runProcess(const std::vector<std::string>& args, std::string& output,
               const std::function<void(const std::string&)>& onLine) {
  int fds[2];
  if (pipe(fds) != 0) return -1;
  pid_t pid = fork();
  if (pid < 0) return -1;
  if (pid == 0) {
    dup2(fds[1], 1);
    dup2(fds[1], 2);
    close(fds[0]);
    close(fds[1]);
    std::vector<char*> argv;
    for (auto& a : args) argv.push_back(const_cast<char*>(a.c_str()));
    argv.push_back(nullptr);
    execvp(argv[0], argv.data());
    std::fprintf(stderr, "No se pudo lanzar: %s (¿está en el PATH?)\n", argv[0]);
    _exit(127);
  }
  close(fds[1]);
  char buf[4096];
  ssize_t n;
  std::string line;
  while ((n = read(fds[0], buf, sizeof(buf))) > 0) {
    output.append(buf, size_t(n));
    for (ssize_t i = 0; i < n; ++i) {
      if (buf[i] == '\n') { if (onLine) onLine(line); line.clear(); }
      else line.push_back(buf[i]);
    }
  }
  if (!line.empty() && onLine) onLine(line);
  close(fds[0]);
  int status = 0;
  waitpid(pid, &status, 0);
  return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}
#endif

#ifdef _WIN32
bool spawnDetached(const std::vector<std::string>& args) {
  std::wstring cmd;
  for (auto& a : args) cmd += (cmd.empty() ? L"" : L" ") + quoteArg(widen(a));
  STARTUPINFOW si{};
  si.cb = sizeof(si);
  PROCESS_INFORMATION pi{};
  std::wstring exe = widen(args.at(0));
  if (!CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, FALSE, DETACHED_PROCESS | CREATE_NEW_PROCESS_GROUP,
                      nullptr, nullptr, &si, &pi))
    return false;
  CloseHandle(pi.hThread);
  CloseHandle(pi.hProcess);
  return true;
}
#else
bool spawnDetached(const std::vector<std::string>& args) {
  pid_t pid = fork();
  if (pid < 0) return false;
  if (pid == 0) {
    // Doble fork: el proceso final no queda como hijo (ni zombi) del que lo lanza
    if (fork() != 0) _exit(0);
    setsid();
    int devnull = open("/dev/null", O_RDWR);
    if (devnull >= 0) {
      dup2(devnull, 0);
      dup2(devnull, 1);
      dup2(devnull, 2);
    }
    std::vector<char*> argv;
    for (auto& a : args) argv.push_back(const_cast<char*>(a.c_str()));
    argv.push_back(nullptr);
    execv(argv[0], argv.data());
    _exit(127);
  }
  int st = 0;
  waitpid(pid, &st, 0);
  return true;
}
#endif


}  // namespace mcrt

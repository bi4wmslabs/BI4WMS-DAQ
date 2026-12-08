// Read-only HTTP file server for the exFAT SD card.
// Added as an incremental feature on top of the stock OASIS firmware.
// Serves a directory listing at "/" and lets the browser download any file
// from the SD-card root with a single click (saved to the PC download folder).
// Runs as a dedicated FreeRTOS task on TCP port 80, alongside the stock
// TCP SCPI server on port 5025. All SD-card access goes through the stock
// storage ownership helpers so USB MSC hand-off stays intact.
//
// Stability hardening (v4.3.2-http):
//   - Task stack raised from 8 KB to 20 KB. The request/response buffers were
//     on the task stack (2 KB + 4 KB) and newlib's floating-point snprintf can
//     consume ~2 KB more; with CANARY stack checking this causes an immediate
//     panic reboot on the first browser request.
//   - All large buffers moved out of the task stack (static, single task).
//   - No floating-point formatting anywhere in the request path.
//   - snprintf return values are clamped before pointer arithmetic.
//   - Diagnostics logs added so a crash can be located precisely.

#include <dirent.h>

namespace {

constexpr uint16_t kHttpPort = 80;
constexpr size_t kHttpRecvBuffer = 2048;
constexpr size_t kHttpSendChunk = 4096;
constexpr int kHttpRecvTimeoutMs = 5000;
constexpr int kHttpSendTimeoutMs = 10000;
constexpr size_t kHttpMaxFilename = 160;

std::atomic<bool> g_http_server_running{false};
int g_http_listen_socket = -1;
TaskHandle_t g_http_server_task = nullptr;

// Single HTTP task, requests handled serially -> static buffers are safe and
// keep the (now smaller) call stack well within the 20 KB task stack.
char g_request_buffer[kHttpRecvBuffer];
char g_send_buffer[kHttpSendChunk];

// Only accept a plain basename in the SD-card root. Blocks path traversal,
// absolute paths and drive/UNC separators.
bool HttpIsSafeFilename(const char* name, size_t len) {
  if (len == 0 || len > kHttpMaxFilename) {
    return false;
  }
  if (name[0] == '/' || name[0] == '\\' || name[0] == '.') {
    return false;
  }
  for (size_t i = 0; i < len; ++i) {
    const char c = name[i];
    if (c == '/' || c == '\\' || c == ':' || c == '\r' || c == '\n') {
      return false;
    }
  }
  return true;
}

std::string HttpHtmlEscape(const char* s) {
  std::string out;
  for (const char* p = s; *p != '\0'; ++p) {
    switch (*p) {
      case '&': out += "&amp;"; break;
      case '<': out += "&lt;"; break;
      case '>': out += "&gt;"; break;
      case '"': out += "&quot;"; break;
      default: out += *p; break;
    }
  }
  return out;
}

std::string HttpUrlEncode(const char* s) {
  static const char kHex[] = "0123456789ABCDEF";
  std::string out;
  for (const unsigned char* p = reinterpret_cast<const unsigned char*>(s); *p != 0; ++p) {
    const unsigned char c = *p;
    if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
        (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~') {
      out += static_cast<char>(c);
    } else {
      out += '%';
      out += kHex[(c >> 4) & 0x0F];
      out += kHex[c & 0x0F];
    }
  }
  return out;
}

int HttpHexValue(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

bool HttpUrlDecode(const char* src, size_t len, char* dst, size_t dst_cap) {
  size_t out = 0;
  for (size_t i = 0; i < len; ++i) {
    if (src[i] == '%' && i + 2 < len) {
      const int hi = HttpHexValue(src[i + 1]);
      const int lo = HttpHexValue(src[i + 2]);
      if (hi >= 0 && lo >= 0) {
        if (out + 1 >= dst_cap) return false;
        dst[out++] = static_cast<char>((hi << 4) | lo);
        i += 2;
        continue;
      }
    }
    if (src[i] == '+') {
      if (out + 1 >= dst_cap) return false;
      dst[out++] = ' ';
      continue;
    }
    if (out + 1 >= dst_cap) return false;
    dst[out++] = src[i];
  }
  dst[out] = '\0';
  return true;
}

bool HttpSendAll(int fd, const void* data, size_t len) {
  const uint8_t* ptr = static_cast<const uint8_t*>(data);
  size_t sent = 0;
  while (sent < len) {
    const int n = send(fd, ptr + sent, len - sent, 0);
    if (n <= 0) return false;
    sent += static_cast<size_t>(n);
  }
  return true;
}

void HttpSendHeader(int fd, int code, const char* reason, const char* content_type,
                    size_t content_len, const char* disposition = nullptr) {
  char header[768];
  int n = std::snprintf(header, sizeof(header),
      "HTTP/1.1 %d %s\r\n"
      "Content-Type: %s\r\n"
      "Content-Length: %u\r\n"
      "Connection: close\r\n"
      "Cache-Control: no-store\r\n",
      code, reason, content_type, static_cast<unsigned>(content_len));
  if (n < 0) n = 0;
  if (n >= static_cast<int>(sizeof(header))) {
    n = static_cast<int>(std::strlen(header));
  }
  if (disposition != nullptr) {
    const int m = std::snprintf(header + n, sizeof(header) - static_cast<size_t>(n),
                                "Content-Disposition: %s\r\n", disposition);
    if (m < 0) {
      n = static_cast<int>(std::strlen(header));
    } else if (n + m >= static_cast<int>(sizeof(header))) {
      n = static_cast<int>(std::strlen(header));
    } else {
      n += m;
    }
  }
  const int tail = std::snprintf(header + n, sizeof(header) - static_cast<size_t>(n), "\r\n");
  if (tail > 0 && n + tail < static_cast<int>(sizeof(header))) {
    n += tail;
  }
  HttpSendAll(fd, header, static_cast<size_t>(n));
}

void HttpSendError(int fd, int code, const char* reason, const char* message) {
  const std::string body = std::string("<!doctype html><meta charset=\"utf-8\">") +
      "<title>" + std::to_string(code) + " " + reason + "</title>" +
      "<h1>" + std::to_string(code) + " " + reason + "</h1><p>" +
      HttpHtmlEscape(message) + "</p>";
  HttpSendHeader(fd, code, reason, "text/html; charset=utf-8", body.size());
  HttpSendAll(fd, body.data(), body.size());
}

// Integer-only formatting: floating-point snprintf in newlib uses a large
// stack frame, which was the main stack-overflow suspect. Tenths are computed
// with integer math so the output is unchanged ("12.3 KB").
std::string HttpFormatSize(size_t bytes) {
  char buf[32];
  if (bytes < 1024) {
    std::snprintf(buf, sizeof(buf), "%u B", static_cast<unsigned>(bytes));
  } else if (bytes < 1024 * 1024) {
    const unsigned whole = static_cast<unsigned>(bytes / 1024);
    const unsigned tenths = static_cast<unsigned>((bytes % 1024) * 10 / 1024);
    std::snprintf(buf, sizeof(buf), "%u.%u KB", whole, tenths);
  } else {
    const unsigned whole = static_cast<unsigned>(bytes / (1024 * 1024));
    const unsigned tenths = static_cast<unsigned>(
        (bytes % (1024 * 1024)) * 10 / (1024 * 1024));
    std::snprintf(buf, sizeof(buf), "%u.%u MB", whole, tenths);
  }
  return buf;
}

// GET / : build an HTML index of the SD-card root.
void HttpHandleIndex(int fd) {
  SerialPrintln("[OASIS] HTTP: build index (mount SD)...");
  if (!EnsureStorageMountedToApp("http-index")) {
    SerialPrintln("[OASIS] HTTP: SD mount FAILED (503).");
    HttpSendError(fd, 503, "Service Unavailable", "SD card is not available");
    return;
  }
  if (g_storage_mutex != nullptr) {
    xSemaphoreTake(g_storage_mutex, portMAX_DELAY);
  }

  std::string rows;
  size_t file_count = 0;
  size_t total_bytes = 0;

  DIR* dir = opendir(kSdMountPoint);
  if (dir != nullptr) {
    struct dirent* entry = nullptr;
    while ((entry = readdir(dir)) != nullptr) {
      const char* name = entry->d_name;
      if (name[0] == '.') {
        continue;
      }
      if (!HttpIsSafeFilename(name, std::strlen(name))) {
        continue;
      }
      const std::string full = BuildSdRootPath(name);
      struct stat st {};
      if (::stat(full.c_str(), &st) != 0 || !S_ISREG(st.st_mode)) {
        continue;
      }
      const size_t size = static_cast<size_t>(st.st_size);
      file_count += 1;
      total_bytes += size;
      const std::string encoded = HttpUrlEncode(name);
      rows += "<tr><td><a href=\"/" + encoded + "\">" + HttpHtmlEscape(name) +
              "</a></td><td class=\"sz\">" + HttpFormatSize(size) +
              "</td><td><a class=\"dl\" href=\"/" + encoded + "\">下载</a></td></tr>";
    }
    closedir(dir);
  }

  if (g_storage_mutex != nullptr) {
    xSemaphoreGive(g_storage_mutex);
  }
  RequestUsbStorageRefresh();

  std::string html =
      "<!doctype html><html lang=\"zh-CN\"><head><meta charset=\"utf-8\">"
      "<meta name=\"viewport\" content=\"width=device-width,initial-scale=1\">"
      "<title>8Ch IEPE DAQ - TF card</title><style>"
      "body{font-family:system-ui,-apple-system,sans-serif;max-width:860px;"
      "margin:32px auto;padding:0 16px;color:#222;line-height:1.5}"
      "h1{font-size:22px;margin-bottom:4px}"
      ".meta{color:#666;font-size:13px;margin-bottom:20px}"
      "table{border-collapse:collapse;width:100%;font-size:14px}"
      "th,td{padding:9px 10px;border-bottom:1px solid #e3e3e3;text-align:left}"
      "th{background:#f5f5f5;font-weight:600}"
      "td.sz{text-align:right;color:#555;white-space:nowrap}"
      "a{color:#0a66c2;text-decoration:none}"
      "a:hover{text-decoration:underline}"
      "a.dl{font-size:13px}"
      "</style></head><body>"
      "<h1>8Ch IEPE DAQ - TF 卡文件</h1>"
      "<div class=\"meta\">" + std::to_string(file_count) + " 个文件，共 " +
      HttpFormatSize(total_bytes) + " · 点击文件名或“下载”保存到电脑</div>"
      "<table><thead><tr><th>文件名</th><th style=\"text-align:right\">大小</th>"
      "<th>操作</th></tr></thead><tbody>" + rows +
      "</tbody></table></body></html>";

  SerialPrintf("[OASIS] HTTP: index built, %u files, %u bytes HTML. Sending.\r\n",
               static_cast<unsigned>(file_count), static_cast<unsigned>(html.size()));
  HttpSendHeader(fd, 200, "OK", "text/html; charset=utf-8", html.size());
  HttpSendAll(fd, html.data(), html.size());
  SerialPrintln("[OASIS] HTTP: index sent.");
}

// GET /<filename> : stream the file out as a binary attachment.
void HttpHandleDownload(int fd, const char* filename) {
  SerialPrintf("[OASIS] HTTP: download '%s' (mount SD)...\r\n", filename);
  if (!EnsureStorageMountedToApp("http-download")) {
    SerialPrintln("[OASIS] HTTP: SD mount FAILED (503).");
    HttpSendError(fd, 503, "Service Unavailable", "SD card is not available");
    return;
  }
  if (g_storage_mutex != nullptr) {
    xSemaphoreTake(g_storage_mutex, portMAX_DELAY);
  }

  const std::string path = BuildSdRootPath(filename);
  struct stat st {};
  if (::stat(path.c_str(), &st) != 0 || !S_ISREG(st.st_mode)) {
    if (g_storage_mutex != nullptr) {
      xSemaphoreGive(g_storage_mutex);
    }
    RequestUsbStorageRefresh();
    HttpSendError(fd, 404, "Not Found", "File not found on SD card");
    return;
  }

  FILE* file = std::fopen(path.c_str(), "rb");
  if (file == nullptr) {
    if (g_storage_mutex != nullptr) {
      xSemaphoreGive(g_storage_mutex);
    }
    RequestUsbStorageRefresh();
    HttpSendError(fd, 404, "Not Found", "Cannot open file on SD card");
    return;
  }

  char disp[512];
  std::snprintf(disp, sizeof(disp), "attachment; filename=\"download\"; filename*=UTF-8''%s",
                HttpUrlEncode(filename).c_str());
  HttpSendHeader(fd, 200, "OK", "application/octet-stream",
                 static_cast<size_t>(st.st_size), disp);
  SerialPrintf("[OASIS] HTTP: streaming %u bytes.\r\n",
               static_cast<unsigned>(st.st_size));

  bool ok = true;
  while (true) {
    const size_t n = std::fread(g_send_buffer, 1, sizeof(g_send_buffer), file);
    if (n > 0 && !HttpSendAll(fd, g_send_buffer, n)) {
      ok = false;
      break;
    }
    if (n < sizeof(g_send_buffer)) {
      if (std::ferror(file) != 0) {
        ok = false;
      }
      break;
    }
  }

  std::fclose(file);
  if (g_storage_mutex != nullptr) {
    xSemaphoreGive(g_storage_mutex);
  }
  if (ok) {
    RequestUsbStorageRefresh();
  }
  SerialPrintln("[OASIS] HTTP: download done.");
}

// Read one HTTP request line + headers (until blank line) with a timeout.
bool HttpReadRequest(int fd, char* buffer, size_t cap, size_t* out_len) {
  size_t total = 0;
  while (total + 1 < cap) {
    const int n = recv(fd, buffer + total, cap - total - 1, 0);
    if (n <= 0) {
      break;
    }
    total += static_cast<size_t>(n);
    buffer[total] = '\0';
    if (std::strstr(buffer, "\r\n\r\n") != nullptr ||
        std::strstr(buffer, "\n\n") != nullptr) {
      break;
    }
  }
  *out_len = total;
  return total > 0;
}

void HttpHandleClient(int fd) {
  size_t request_len = 0;
  if (!HttpReadRequest(fd, g_request_buffer, sizeof(g_request_buffer), &request_len)) {
    return;
  }

  char method[16] = {};
  char target[kHttpMaxFilename + 32] = {};
  if (std::sscanf(g_request_buffer, "%15s %191s", method, target) < 2) {
    HttpSendError(fd, 400, "Bad Request", "Malformed request");
    return;
  }
  SerialPrintf("[OASIS] HTTP request: %s %s\r\n", method, target);

  const bool is_get = (std::strcmp(method, "GET") == 0);
  const bool is_head = (std::strcmp(method, "HEAD") == 0);
  if (!is_get && !is_head) {
    HttpSendError(fd, 405, "Method Not Allowed", "Only GET and HEAD are supported");
    return;
  }

  // Strip query string.
  char* query = std::strchr(target, '?');
  if (query != nullptr) {
    *query = '\0';
  }

  const size_t target_len = std::strlen(target);
  if (target_len == 0 || std::strcmp(target, "/") == 0) {
    HttpHandleIndex(fd);
    return;
  }

  if (target[0] != '/') {
    HttpSendError(fd, 400, "Bad Request", "Invalid path");
    return;
  }

  char filename[kHttpMaxFilename + 1] = {};
  if (!HttpUrlDecode(target + 1, target_len - 1, filename, sizeof(filename)) ||
      !HttpIsSafeFilename(filename, std::strlen(filename))) {
    HttpSendError(fd, 403, "Forbidden", "Invalid or unsafe filename");
    return;
  }

  HttpHandleDownload(fd, filename);
}

void HttpServerTask(void*) {
  int fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  if (fd < 0) {
    SerialPrintln("[OASIS] ERROR - HTTP socket creation failed.");
    g_http_server_running = false;
    g_http_server_task = nullptr;
    vTaskDelete(nullptr);
    return;
  }

  int one = 1;
  setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));

  sockaddr_in addr = {};
  addr.sin_family = AF_INET;
  addr.sin_addr.s_addr = htonl(INADDR_ANY);
  addr.sin_port = htons(kHttpPort);
  if (bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
    SerialPrintln("[OASIS] ERROR - HTTP bind to TCP 80 failed.");
    close(fd);
    g_http_server_running = false;
    g_http_server_task = nullptr;
    vTaskDelete(nullptr);
    return;
  }
  listen(fd, 4);
  g_http_listen_socket = fd;
  SerialPrintln("[OASIS] HTTP file server listening on http://192.168.4.1/");

  while (g_http_server_running.load()) {
    sockaddr_in peer = {};
    socklen_t peer_len = sizeof(peer);
    const int client = accept(fd, reinterpret_cast<sockaddr*>(&peer), &peer_len);
    if (client < 0) {
      if (!g_http_server_running.load()) {
        break;
      }
      continue;
    }

    const struct timeval tv = {kHttpRecvTimeoutMs / 1000,
        static_cast<suseconds_t>((kHttpRecvTimeoutMs % 1000) * 1000)};
    setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    const struct timeval sv = {kHttpSendTimeoutMs / 1000,
        static_cast<suseconds_t>((kHttpSendTimeoutMs % 1000) * 1000)};
    setsockopt(client, SOL_SOCKET, SO_SNDTIMEO, &sv, sizeof(sv));

    HttpHandleClient(client);
    close(client);
  }

  close(fd);
  g_http_listen_socket = -1;
  g_http_server_task = nullptr;
  vTaskDelete(nullptr);
}

}  // namespace

void StartHttpServerTask() {
  if (g_http_server_running.load()) {
    return;
  }
  g_http_server_running = true;
  // 20 KB stack: request handling uses std::string + fopen/fread/stat and the
  // SD/TinyUSB ownership switch; 8 KB was too small and overflowed the CANARY.
  xTaskCreatePinnedToCore(HttpServerTask, "OasisHttpServer", 20480, nullptr, 4,
                          &g_http_server_task, 0);
}

void StopHttpServer() {
  g_http_server_running = false;
  const int fd = g_http_listen_socket;
  if (fd >= 0) {
    shutdown(fd, SHUT_RDWR);
    close(fd);
    g_http_listen_socket = -1;
  }
  int guard = 0;
  while (g_http_server_task != nullptr && guard++ < 200) {
    vTaskDelay(pdMS_TO_TICKS(10));
  }
}

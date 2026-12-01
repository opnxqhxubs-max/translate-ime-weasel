#include "stdafx.h"
#include "TranslateClient.h"

#include <WeaselUtility.h>
#include <winhttp.h>

#include <algorithm>
#include <chrono>
#include <sstream>

#include <boost/property_tree/json_parser.hpp>
#include <boost/property_tree/ptree.hpp>

#pragma comment(lib, "winhttp.lib")

namespace translate_ime {

namespace {

std::string JsonString(const std::string& utf8) {
  std::string out;
  out.reserve(utf8.size() + 2);
  out.push_back('"');
  for (unsigned char c : utf8) {
    switch (c) {
      case '"':
        out += "\\\"";
        break;
      case '\\':
        out += "\\\\";
        break;
      case '\n':
        out += "\\n";
        break;
      case '\r':
        out += "\\r";
        break;
      case '\t':
        out += "\\t";
        break;
      default:
        if (c < 0x20) {
          char buf[8];
          sprintf_s(buf, "\\u%04x", c);
          out += buf;
        } else {
          out.push_back((char)c);
        }
    }
  }
  out.push_back('"');
  return out;
}

std::string JsonString(const std::wstring& text) {
  return JsonString(wtou8(text));
}

std::wstring Field(const boost::property_tree::ptree& tree, const char* key) {
  auto value = tree.get_optional<std::string>(key);
  return value ? u8tow(*value) : std::wstring();
}

bool ParseJson(const std::string& text, boost::property_tree::ptree& tree) {
  try {
    std::istringstream in(text);
    boost::property_tree::read_json(in, tree);
    return true;
  } catch (...) {
    return false;
  }
}

std::wstring DescribeError(DWORD code, int port) {
  switch (code) {
    case ERROR_WINHTTP_CANNOT_CONNECT:
    case ERROR_WINHTTP_CONNECTION_ERROR:
      return L"连不上翻译服务 127.0.0.1:" + std::to_wstring(port) +
             L"（TranslatorAgent 没开？）";
    case ERROR_WINHTTP_TIMEOUT:
      return L"翻译服务超时";
    case ERROR_WINHTTP_OPERATION_CANCELLED:
      return L"已取消";
    default:
      return L"请求翻译服务失败（错误 " + std::to_wstring(code) + L"）";
  }
}

std::wstring DefaultTokenPath() {
  wchar_t buf[MAX_PATH] = {0};
  DWORD n = ExpandEnvironmentStringsW(L"%APPDATA%\\TranslatorAgent\\auth.token",
                                      buf, _countof(buf));
  if (n == 0 || n >= _countof(buf))
    return std::wstring();
  return std::wstring(buf);
}

struct AsyncState {
  HANDLE done = nullptr;
  HANDLE closed = nullptr;
  DWORD bytes = 0;
  DWORD error = 0;
  bool failed = false;
};

void CALLBACK OnWinHttpStatus(HINTERNET /*hInternet*/,
                              DWORD_PTR dwContext,
                              DWORD dwInternetStatus,
                              LPVOID lpvStatusInformation,
                              DWORD dwStatusInformationLength) {
  auto* st = reinterpret_cast<AsyncState*>(dwContext);
  if (!st)
    return;
  switch (dwInternetStatus) {
    case WINHTTP_CALLBACK_STATUS_SENDREQUEST_COMPLETE:
    case WINHTTP_CALLBACK_STATUS_HEADERS_AVAILABLE:
      SetEvent(st->done);
      break;
    case WINHTTP_CALLBACK_STATUS_DATA_AVAILABLE:
      st->bytes = lpvStatusInformation
                      ? *reinterpret_cast<DWORD*>(lpvStatusInformation)
                      : 0;
      SetEvent(st->done);
      break;
    case WINHTTP_CALLBACK_STATUS_READ_COMPLETE:
      st->bytes = dwStatusInformationLength;
      SetEvent(st->done);
      break;
    case WINHTTP_CALLBACK_STATUS_REQUEST_ERROR:
      st->error =
          lpvStatusInformation
              ? reinterpret_cast<WINHTTP_ASYNC_RESULT*>(lpvStatusInformation)
                    ->dwError
              : ERROR_WINHTTP_INTERNAL_ERROR;
      st->failed = true;
      SetEvent(st->done);
      break;
    case WINHTTP_CALLBACK_STATUS_HANDLE_CLOSING:
      SetEvent(st->closed);
      break;
  }
}

}  // namespace

Worker::Worker() {
  stop_event_ = CreateEventW(NULL, TRUE, FALSE, NULL);
  session_ = WinHttpOpen(L"translate-ime/TranslateIMEServer",
                         WINHTTP_ACCESS_TYPE_NO_PROXY, WINHTTP_NO_PROXY_NAME,
                         WINHTTP_NO_PROXY_BYPASS, WINHTTP_FLAG_ASYNC);
  thread_ = std::thread([this] { Run(); });
}

Worker::~Worker() {
  {
    std::lock_guard<std::mutex> lock(mutex_);
    stop_ = true;
  }
  if (stop_event_)
    SetEvent(stop_event_);
  cv_.notify_all();
  if (thread_.joinable())
    thread_.join();
  if (session_)
    WinHttpCloseHandle(session_);
  if (stop_event_)
    CloseHandle(stop_event_);
}

void Worker::Configure(int port,
                       int timeout_ms,
                       int debounce_ms,
                       const std::wstring& token_file) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (port > 0 && port < 65536)
    port_ = port;
  if (timeout_ms > 0)
    timeout_ms_ = timeout_ms;
  if (debounce_ms >= 0)
    debounce_ms_ = debounce_ms;
  token_file_ = token_file;
}

void Worker::Submit(unsigned long session, Request req) {
  {
    std::lock_guard<std::mutex> lock(mutex_);
    Slot& slot = slots_[session];
    const bool cycle = req.cycle_lang || (slot.pending && slot.req.cycle_lang);
    slot.req = std::move(req);
    slot.req.cycle_lang = cycle;
    slot.pending = true;
    ++slot.gen;
  }
  cv_.notify_all();
}

void Worker::Cancel(unsigned long session) {
  {
    std::lock_guard<std::mutex> lock(mutex_);
    slots_.erase(session);
    results_.erase(session);
  }
  cv_.notify_all();
}

void Worker::CancelAll() {
  {
    std::lock_guard<std::mutex> lock(mutex_);
    slots_.clear();
    results_.clear();
  }
  cv_.notify_all();
}

void Worker::RememberStyle(const std::string& app, const std::string& style) {
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (style_posts_.size() < 16)
      style_posts_.emplace_back(app, style);
  }
  cv_.notify_all();
}

bool Worker::GetResult(unsigned long session, uint64_t seq, Result& out) {
  std::lock_guard<std::mutex> lock(mutex_);
  auto it = results_.find(session);
  if (it == results_.end() || it->second.seq != seq)
    return false;
  out = it->second;
  return true;
}

void Worker::Run() {
  using clock = std::chrono::steady_clock;
  std::unique_lock<std::mutex> lock(mutex_);
  for (;;) {
    cv_.wait(lock, [this] {
      return stop_ || !style_posts_.empty() ||
             std::any_of(slots_.begin(), slots_.end(),
                         [](const auto& s) { return s.second.pending; });
    });
    if (stop_)
      return;
    if (!style_posts_.empty()) {  // remembered styles: no debounce, no result
      auto post = style_posts_.front();
      style_posts_.erase(style_posts_.begin());
      lock.unlock();
      unsigned long status = 0;
      std::string response;
      std::wstring error;
      Post(L"/style",
           "{\"app\":" + JsonString(post.first) +
               ",\"style\":" + JsonString(post.second) + "}",
           status, response, error);
      lock.lock();
      continue;
    }
    auto it = std::find_if(slots_.begin(), slots_.end(),
                           [](const auto& s) { return s.second.pending; });
    const unsigned long session = it->first;
    const uint64_t gen = it->second.gen;
    // debounce: wait until the text stops changing for a while
    const auto deadline =
        clock::now() + std::chrono::milliseconds(debounce_ms_);
    const bool changed = cv_.wait_until(lock, deadline, [&] {
      auto s = slots_.find(session);
      return stop_ || s == slots_.end() || s->second.gen != gen;
    });
    if (stop_)
      return;
    if (changed)
      continue;  // newer text (or cancelled): start over
    Slot& slot = slots_[session];
    slot.pending = false;
    Request req = slot.req;
    slot.req.cycle_lang = false;
    lock.unlock();
    Result result = Translate(req);
    lock.lock();
    if (stop_)
      return;
    // keep it only if nothing newer was typed in the meantime
    auto s = slots_.find(session);
    if (s != slots_.end() && s->second.req.seq == req.seq)
      results_[session] = std::move(result);
  }
}

Result Worker::Translate(const Request& req) {
  Result result;
  result.seq = req.seq;
  unsigned long status = 0;
  std::string response;
  std::wstring error;
  boost::property_tree::ptree tree;

  if (req.cycle_lang) {
    std::string body = "{\"app\":" + JsonString(req.app) + "}";
    if (!Post(L"/lang/cycle", body, status, response, error)) {
      result.error = error;
      return result;
    }
    if (status == 401) {
      result.error = L"翻译服务认证失败（请重启 TranslatorAgent）";
      return result;
    }
    if (status != 200 || !ParseJson(response, tree)) {
      result.error = L"切换语言失败（HTTP " + std::to_wstring(status) + L"）";
      return result;
    }
    result.target_lang = Field(tree, "target_lang");
    result.target_name = Field(tree, "name");
    tree.clear();
  }
  if (req.text.empty())
    return result;

  std::string body = "{\"text\":" + JsonString(req.text);
  if (!req.app.empty())
    body += ",\"app\":" + JsonString(req.app);
  if (!req.history.empty()) {
    body += ",\"history\":[";
    for (size_t i = 0; i < req.history.size(); ++i) {
      if (i)
        body += ',';
      body += JsonString(req.history[i]);
    }
    body += ']';
  }
  body += '}';
  if (!Post(L"/translate", body, status, response, error)) {
    result.error = error;
    return result;
  }
  if (status == 401) {
    result.error = L"翻译服务认证失败（请重启 TranslatorAgent）";
    return result;
  }
  if (!ParseJson(response, tree)) {
    result.error =
        L"翻译服务返回的不是 JSON（HTTP " + std::to_wstring(status) + L"）";
    return result;
  }
  result.formal = Field(tree, "formal");
  result.casual = Field(tree, "casual");
  result.back_formal = Field(tree, "back_formal");
  result.back_casual = Field(tree, "back_casual");
  result.style = Field(tree, "style");
  result.target_lang = Field(tree, "target_lang");
  std::wstring name = Field(tree, "target_name");
  if (!name.empty())
    result.target_name = name;
  else if (result.target_name.empty())
    result.target_name = result.target_lang;
  result.warning = Field(tree, "warning");
  result.error = Field(tree, "error");
  if (result.error.empty() && status != 200)
    result.error = L"HTTP " + std::to_wstring(status);
  if (result.error.empty() && result.formal.empty() && result.casual.empty())
    result.error = L"翻译结果是空的";
  return result;
}

std::wstring Worker::LoadAuthToken(bool force_reload) {
  std::wstring path;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    path = token_file_;
  }
  if (path.empty())
    path = DefaultTokenPath();
  if (path.empty())
    return std::wstring();

  WIN32_FILE_ATTRIBUTE_DATA fad = {};
  if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fad)) {
    cached_token_.clear();
    cached_token_mtime_ = 0;
    return std::wstring();
  }
  const uint64_t mtime =
      (static_cast<uint64_t>(fad.ftLastWriteTime.dwHighDateTime) << 32) |
      fad.ftLastWriteTime.dwLowDateTime;
  if (!force_reload && !cached_token_.empty() && cached_token_path_ == path &&
      cached_token_mtime_ == mtime) {
    return cached_token_;
  }

  HANDLE f = CreateFileW(path.c_str(), GENERIC_READ,
                         FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                         NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
  if (f == INVALID_HANDLE_VALUE)
    return std::wstring();
  char buf[256] = {0};
  DWORD read = 0;
  const BOOL ok = ReadFile(f, buf, sizeof(buf) - 1, &read, NULL);
  CloseHandle(f);
  if (!ok || read == 0)
    return std::wstring();

  std::wstring token;
  size_t start = 0;
  if (read >= 3 && (unsigned char)buf[0] == 0xEF &&
      (unsigned char)buf[1] == 0xBB && (unsigned char)buf[2] == 0xBF) {
    start = 3;
  }
  for (size_t i = start; i < read; ++i) {
    unsigned char c = static_cast<unsigned char>(buf[i]);
    // Keep only printable non-whitespace ASCII so a corrupted file cannot
    // inject HTTP header separators.
    if (c >= 0x21 && c <= 0x7E)
      token.push_back(static_cast<wchar_t>(c));
  }
  cached_token_ = token;
  cached_token_mtime_ = mtime;
  cached_token_path_ = path;
  return cached_token_;
}

bool Worker::Post(const wchar_t* path,
                  const std::string& body,
                  unsigned long& status,
                  std::string& response,
                  std::wstring& error) {
  int port, timeout;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    port = port_;
    timeout = timeout_ms_;
  }
  const std::wstring token = LoadAuthToken(false);
  if (!PostOnce(path, body, token, port, timeout, status, response, error))
    return false;
  if (status == 401) {
    // TranslatorAgent may have restarted and rotated auth.token: reload once.
    const std::wstring fresh = LoadAuthToken(true);
    if (!fresh.empty() && fresh != token) {
      return PostOnce(path, body, fresh, port, timeout, status, response,
                      error);
    }
  }
  return true;
}

bool Worker::PostOnce(const wchar_t* path,
                      const std::string& body,
                      const std::wstring& token,
                      int port,
                      int timeout,
                      unsigned long& status,
                      std::string& response,
                      std::wstring& error) {
  status = 0;
  response.clear();
  error.clear();
  if (!session_ || !stop_event_) {
    error = DescribeError(GetLastError(), port);
    return false;
  }
  if (WaitForSingleObject(stop_event_, 0) == WAIT_OBJECT_0) {
    error = DescribeError(ERROR_WINHTTP_OPERATION_CANCELLED, port);
    return false;
  }

  HINTERNET connect =
      WinHttpConnect(session_, L"127.0.0.1", (INTERNET_PORT)port, 0);
  if (!connect) {
    error = DescribeError(GetLastError(), port);
    return false;
  }
  HINTERNET request =
      WinHttpOpenRequest(connect, L"POST", path, NULL, WINHTTP_NO_REFERER,
                         WINHTTP_DEFAULT_ACCEPT_TYPES, 0);
  if (!request) {
    error = DescribeError(GetLastError(), port);
    WinHttpCloseHandle(connect);
    return false;
  }
  WinHttpSetTimeouts(request, timeout, timeout, timeout, timeout);

  AsyncState state;
  state.done = CreateEventW(NULL, FALSE, FALSE, NULL);
  state.closed = CreateEventW(NULL, TRUE, FALSE, NULL);
  if (!state.done || !state.closed) {
    error = DescribeError(GetLastError(), port);
    if (state.done)
      CloseHandle(state.done);
    if (state.closed)
      CloseHandle(state.closed);
    WinHttpCloseHandle(request);
    WinHttpCloseHandle(connect);
    return false;
  }

  DWORD_PTR ctx = reinterpret_cast<DWORD_PTR>(&state);
  bool cb_installed = false;
  if (WinHttpSetOption(request, WINHTTP_OPTION_CONTEXT_VALUE, &ctx,
                       sizeof(ctx)) &&
      WinHttpSetStatusCallback(
          request, OnWinHttpStatus,
          WINHTTP_CALLBACK_FLAG_ALL_COMPLETIONS | WINHTTP_CALLBACK_FLAG_HANDLES,
          0) != WINHTTP_INVALID_STATUS_CALLBACK) {
    cb_installed = true;
  }

  DWORD err_code = 0;
  auto wait_done = [&]() -> bool {
    HANDLE handles[2] = {state.done, stop_event_};
    const DWORD w =
        WaitForMultipleObjects(2, handles, FALSE, static_cast<DWORD>(timeout));
    if (w == WAIT_OBJECT_0) {
      if (state.failed) {
        err_code = state.error;
        return false;
      }
      return true;
    }
    err_code = (w == WAIT_OBJECT_0 + 1) ? ERROR_WINHTTP_OPERATION_CANCELLED
                                        : ERROR_WINHTTP_TIMEOUT;
    return false;
  };

  std::wstring headers = L"Content-Type: application/json; charset=utf-8\r\n";
  if (!token.empty())
    headers += L"X-Translator-Token: " + token + L"\r\n";

  bool ok = cb_installed;
  if (!ok) {
    err_code = GetLastError();
  } else {
    if (!WinHttpSendRequest(
            request, headers.c_str(), static_cast<DWORD>(headers.size()),
            (LPVOID)body.data(), static_cast<DWORD>(body.size()),
            static_cast<DWORD>(body.size()), ctx)) {
      err_code = GetLastError();
      ok = false;
    } else if (!wait_done()) {
      ok = false;
    }
  }
  if (ok) {
    if (!WinHttpReceiveResponse(request, NULL)) {
      err_code = GetLastError();
      ok = false;
    } else if (!wait_done()) {
      ok = false;
    }
  }
  if (ok) {
    DWORD code = 0, size = sizeof(code);
    WinHttpQueryHeaders(
        request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
        WINHTTP_HEADER_NAME_BY_INDEX, &code, &size, WINHTTP_NO_HEADER_INDEX);
    status = code;
    for (;;) {
      state.bytes = 0;
      if (!WinHttpQueryDataAvailable(request, NULL)) {
        err_code = GetLastError();
        ok = false;
        break;
      }
      if (!wait_done()) {
        ok = false;
        break;
      }
      if (!state.bytes)
        break;
      const DWORD to_read =
          state.bytes < (64 * 1024) ? state.bytes : (64 * 1024);
      std::string chunk(to_read, '\0');
      state.bytes = 0;
      if (!WinHttpReadData(request, &chunk[0], to_read, NULL)) {
        err_code = GetLastError();
        ok = false;
        break;
      }
      if (!wait_done()) {
        ok = false;
        break;
      }
      response.append(chunk.data(), state.bytes);
      if (response.size() > (1 << 20))  // 1 MB is plenty for a sentence
        break;
    }
  }
  if (!ok)
    error = DescribeError(err_code, port);

  // Close the request solely on the worker thread and wait for HANDLE_CLOSING
  // so no asynchronous WinHTTP callback can touch AsyncState after return.
  WinHttpCloseHandle(request);
  if (cb_installed)
    WaitForSingleObject(state.closed, 5000);
  WinHttpCloseHandle(connect);
  CloseHandle(state.done);
  CloseHandle(state.closed);
  return ok;
}

}  // namespace translate_ime

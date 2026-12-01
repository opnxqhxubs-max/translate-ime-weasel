#pragma once
// translate-ime: background client of TranslatorAgent (SPEC 3.7).
//
// The pipe threads never wait for the network: they only Submit() the latest
// text of a session and poll GetResult(). One worker thread debounces the
// requests and talks to the agent on 127.0.0.1 with WinHTTP (no proxy, async
// handles owned solely by the worker thread, authenticated via auth.token).
// Lock order: g_api_mutex (held by the pipe thread) -> Worker::mutex_. The
// worker itself never touches g_api_mutex.

#include <condition_variable>
#include <cstdint>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace translate_ime {

struct Result {
  uint64_t seq = 0;
  std::wstring formal;
  std::wstring casual;
  std::wstring back_formal;
  std::wstring back_casual;
  std::wstring style;        // "formal" / "casual", the app's default
  std::wstring target_lang;  // language code, e.g. "en"
  std::wstring target_name;  // display name, e.g. "English"
  std::wstring error;        // non-empty: translation failed
  std::wstring warning;
};

struct Request {
  uint64_t seq = 0;
  std::wstring text;
  std::string app;  // UTF-8 exe name, lower case
  std::vector<std::wstring> history;
  bool cycle_lang = false;  // call /lang/cycle before translating
};

class Worker {
 public:
  Worker();
  ~Worker();
  void Configure(int port,
                 int timeout_ms,
                 int debounce_ms,
                 const std::wstring& token_file = std::wstring());
  // Replaces whatever is waiting for this session (only the newest text
  // matters). cycle_lang requests are kept until they have been sent.
  void Submit(unsigned long session, Request req);
  // Forgets the session: queued request and result. A request already on
  // the wire is dropped when it comes back.
  void Cancel(unsigned long session);
  void CancelAll();
  // True when the result for exactly this seq has arrived.
  bool GetResult(unsigned long session, uint64_t seq, Result& out);
  // The user committed this style in this app on purpose: the agent makes it
  // the app's default (M6). Fire and forget, sent by the worker thread.
  void RememberStyle(const std::string& app, const std::string& style);

 private:
  struct Slot {
    Request req;
    uint64_t gen = 0;
    bool pending = false;
  };
  void Run();
  Result Translate(const Request& req);
  bool Post(const wchar_t* path,
            const std::string& body,
            unsigned long& status,
            std::string& response,
            std::wstring& error);
  bool PostOnce(const wchar_t* path,
                const std::string& body,
                const std::wstring& token,
                int port,
                int timeout,
                unsigned long& status,
                std::string& response,
                std::wstring& error);
  std::wstring LoadAuthToken(bool force_reload);

  std::mutex mutex_;
  std::condition_variable cv_;
  std::map<unsigned long, Slot> slots_;
  std::map<unsigned long, Result> results_;
  std::vector<std::pair<std::string, std::string>> style_posts_;
  bool stop_ = false;
  int port_ = 18765;
  int timeout_ms_ = 10000;
  int debounce_ms_ = 250;
  std::wstring token_file_;
  // Worker-thread-only auth token cache.
  std::wstring cached_token_;
  uint64_t cached_token_mtime_ = 0;
  std::wstring cached_token_path_;
  void* session_ = nullptr;  // HINTERNET from WinHttpOpen (WINHTTP_FLAG_ASYNC)
  void* stop_event_ = nullptr;  // manual-reset HANDLE signaled in ~Worker()
  std::thread thread_;
};

}  // namespace translate_ime

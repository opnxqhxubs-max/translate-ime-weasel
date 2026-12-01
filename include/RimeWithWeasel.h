#pragma once
#include <WeaselIPC.h>
#include <WeaselUI.h>
#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <mutex>

#include <rime_api.h>

namespace translate_ime {
class Worker;
struct Result;
}  // namespace translate_ime

struct CaseInsensitiveCompare {
  bool operator()(const std::string& str1, const std::string& str2) const {
    std::string str1Lower, str2Lower;
    std::transform(str1.begin(), str1.end(), std::back_inserter(str1Lower),
                   [](char c) { return std::tolower(c); });
    std::transform(str2.begin(), str2.end(), std::back_inserter(str2Lower),
                   [](char c) { return std::tolower(c); });
    return str1Lower < str2Lower;
  }
};

typedef std::map<std::string, bool> AppOptions;
typedef std::map<std::string, AppOptions, CaseInsensitiveCompare>
    AppOptionsByAppName;

struct SessionStatus {
  SessionStatus() : style(weasel::UIStyle()), __synced(false), session_id(0) {
    RIME_STRUCT(RimeStatus, status);
  }
  weasel::UIStyle style;
  RimeStatus status;
  bool __synced;
  RimeSessionId session_id;
};
typedef std::map<DWORD, SessionStatus> SessionStatusMap;
typedef DWORD WeaselSessionId;

// translate-ime: per-session state of the translation buffer (SPEC 3.2).
struct TranslateState {
  std::wstring buffer;  // zh_buffer: Chinese waiting to be translated
  uint64_t seq = 0;     // bumped whenever buffer (or target language) changes
  bool pending_commit = false;  // Enter pressed before the result arrived
  int pending_which = -1;       // item to commit then, -1 = highlighted one
  int selected = -1;            // 0 formal, 1 casual, 2 original; -1 = default
  int default_selected = 1;     // from the agent's style for this app
  int mouse_select = -1;        // item clicked, committed on the VK_SELECT key
  bool cycling = false;         // waiting for /lang/cycle
  std::wstring commit;          // text to send with the next reply
  std::wstring target_name;     // last known target language name
  std::set<int> eaten_keys;     // key-downs we ate; eat their key-ups too
  std::deque<std::wstring> history;  // last committed translations
  bool password_field = false;       // M4: focus is in a password field
  bool refresh_capable = false;  // M4: the front end polls (WEASEL_IPC_REFRESH)
};
typedef std::map<DWORD, TranslateState> TranslateStateMap;

void LoadWeaselUIStyle(RimeConfig* config,
                       weasel::UIStyle& style,
                       bool initialize = true,
                       const std::string& color_scheme = std::string());

class RimeWithWeaselHandler : public weasel::RequestHandler {
 public:
  RimeWithWeaselHandler(weasel::UI* ui);
  virtual ~RimeWithWeaselHandler();
  virtual void Initialize();
  virtual void Finalize();
  virtual DWORD FindSession(WeaselSessionId ipc_id);
  virtual DWORD AddSession(LPWSTR buffer, EatLine eat = 0);
  virtual DWORD RemoveSession(WeaselSessionId ipc_id);
  virtual BOOL ProcessKeyEvent(weasel::KeyEvent keyEvent,
                               WeaselSessionId ipc_id,
                               EatLine eat);
  virtual void CommitComposition(WeaselSessionId ipc_id);
  virtual void ClearComposition(WeaselSessionId ipc_id);
  virtual void SelectCandidateOnCurrentPage(size_t index,
                                            WeaselSessionId ipc_id);
  virtual bool HighlightCandidateOnCurrentPage(size_t index,
                                               WeaselSessionId ipc_id,
                                               EatLine eat);
  virtual bool ChangePage(bool backward, WeaselSessionId ipc_id, EatLine eat);
  virtual void FocusIn(DWORD param, WeaselSessionId ipc_id);
  virtual void FocusOut(DWORD param, WeaselSessionId ipc_id);
  virtual void UpdateInputPosition(RECT const& rc, WeaselSessionId ipc_id);
  virtual void StartMaintenance();
  virtual void EndMaintenance();
  virtual void SetOption(WeaselSessionId ipc_id,
                         const std::string& opt,
                         bool val);
  virtual void UpdateColorTheme(BOOL darkMode);
  virtual BOOL Refresh(WeaselSessionId ipc_id, EatLine eat);
  virtual void SetPasswordField(WeaselSessionId ipc_id, bool password);

  void OnUpdateUI(std::function<void()> const& cb);

 private:
  void _Setup();
  bool _IsDeployerRunning();
  void _UpdateUI(WeaselSessionId ipc_id);
  void _LoadSchemaSpecificSettings(WeaselSessionId ipc_id,
                                   const std::string& schema_id);
  void _LoadAppInlinePreeditSet(WeaselSessionId ipc_id,
                                bool ignore_app_name = false);
  bool _ShowMessage(weasel::Context& ctx, weasel::Status& status);
  bool _Respond(WeaselSessionId ipc_id, EatLine eat);
  void _ReadClientInfo(WeaselSessionId ipc_id, LPWSTR buffer);
  void _GetCandidateInfo(weasel::CandidateInfo& cinfo, RimeContext& ctx);
  void _GetStatus(weasel::Status& stat,
                  WeaselSessionId ipc_id,
                  weasel::Context& ctx);
  void _GetContext(weasel::Context& ctx, RimeSessionId session_id);
  void _UpdateShowNotifications(RimeConfig* config, bool initialize = false);

  void _UpdateInlinePreeditStatus(WeaselSessionId ipc_id);

  // translate-ime (SPEC 3)
  BOOL _RimeProcessKey(weasel::KeyEvent keyEvent, RimeSessionId session_id);
  BOOL _TranslateProcessKey(weasel::KeyEvent keyEvent, WeaselSessionId ipc_id);
  bool _TranslateOn(WeaselSessionId ipc_id);
  bool _TranslateOwnMenu(WeaselSessionId ipc_id);
  void _TranslateAppend(WeaselSessionId ipc_id, const std::wstring& text);
  void _TranslateSubmit(WeaselSessionId ipc_id, bool cycle_lang);
  void _TranslateEnter(WeaselSessionId ipc_id, int which);
  bool _TranslateCommit(WeaselSessionId ipc_id, int which);
  void _TranslateReset(WeaselSessionId ipc_id);
  int _TranslateSelected(TranslateState& tr, const translate_ime::Result* r);
  std::wstring _TranslateAux(WeaselSessionId ipc_id, bool rime_composing);
  void _TranslateMenu(WeaselSessionId ipc_id, weasel::CandidateInfo& cinfo);
  void _LoadTranslateSettings(RimeConfig* config);
  TranslateStateMap m_translate;
  std::unique_ptr<translate_ime::Worker> m_translator;
  int m_lang_cycle_keycode;
  int m_lang_cycle_mask;

  RimeSessionId to_session_id(WeaselSessionId ipc_id) {
    return m_session_status_map[ipc_id].session_id;
  }
  SessionStatus& get_session_status(WeaselSessionId ipc_id) {
    return m_session_status_map[ipc_id];
  }
  SessionStatus& new_session_status(WeaselSessionId ipc_id) {
    return m_session_status_map[ipc_id] = SessionStatus();
  }

  AppOptionsByAppName m_app_options;
  weasel::UI* m_ui;  // reference
  DWORD m_active_session;
  bool m_disabled;
  std::string m_last_schema_id;
  std::string m_last_app_name;
  weasel::UIStyle m_base_style;
  std::map<std::string, bool> m_show_notifications;
  std::map<std::string, bool> m_show_notifications_base;
  std::function<void()> _UpdateUICallback;

  static void OnNotify(void* context_object,
                       uintptr_t session_id,
                       const char* message_type,
                       const char* message_value);
  static std::string m_message_type;
  static std::string m_message_value;
  static std::string m_message_label;
  static std::string m_option_name;
  static std::mutex m_notifier_mutex;
  SessionStatusMap m_session_status_map;
  bool m_current_dark_mode;
  bool m_global_ascii_mode;
  int m_show_notifications_time;
  DWORD m_pid;
};

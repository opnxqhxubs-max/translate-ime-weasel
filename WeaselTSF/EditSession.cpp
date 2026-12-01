#include "stdafx.h"
#include "WeaselTSF.h"
#include "CandidateList.h"
#include "EditSession.h"
#include "ResponseParser.h"

#include <InputScope.h>
#include <mutex>

STDMETHODIMP WeaselTSF::DoEditSession(TfEditCookie ec) {
  // the reply of the request sent right before _UpdateComposition
  _responseUnread = false;
  return _ApplyResponse(ec, _pEditSessionContext);
}

HRESULT WeaselTSF::_ApplyResponse(TfEditCookie ec,
                                  com_ptr<ITfContext> pContext) {
  if (pContext == nullptr)
    return S_OK;
  // get commit string from server
  std::wstring commit;
  weasel::Config config;
  auto context = std::make_shared<weasel::Context>();
  weasel::ResponseParser parser(&commit, context.get(), &_status, &config,
                                &_cand->style());

  bool ok = m_client.GetResponseData(std::ref(parser));

  _UpdateLanguageBar(_status);

  bool compositionEnded = false;
  if (ok && _status.composing) {
    _pendingUIContext = context;
    _pendingUIStatus = _status;
    _hasPendingUI = true;
  }
  if (ok) {
    compositionEnded = false;
    if (!commit.empty()) {
      // For auto-selecting, commit and preedit can both exist.
      // Commit the old TSF composition. If Rime immediately has a new
      // preedit (top-word input), _EndComposition() drops the local pointer
      // synchronously, so the following state check starts a new TSF
      // composition instead of observing the old one.
      if (!_IsComposing()) {
        _StartComposition(pContext,
                          _fCUASWorkaroundEnabled && !config.inline_preedit);
      }
      _InsertText(pContext, commit);
      // Keep the candidate UI alive while the replacement composition is
      // being created; otherwise the key-down path destroys the old window
      // and the new one cannot be positioned until key-up.
      _EndComposition(pContext, false, !_status.composing);
      compositionEnded = true;
      _committed = TRUE;
    } else {
      _committed = FALSE;
    }
    if (_status.composing && (compositionEnded || !_IsComposing())) {
      _StartComposition(pContext,
                        _fCUASWorkaroundEnabled && !config.inline_preedit);
    } else if (!_status.composing && _IsComposing()) {
      _EndComposition(pContext, true);
    }
    if (_IsComposing() && config.inline_preedit) {
      _ShowInlinePreedit(pContext, context);
    }
  }

  // For a normal update, position the panel before publishing new candidates.
  // After a commit, the replacement composition's extent session flushes the
  // pending UI from _SetCompositionPosition().
  if (ok && _IsComposing() && !compositionEnded)
    _UpdateCompositionWindow(pContext);

  // Wait for the current composition's real text extent before painting new
  // candidates. This avoids one frame at the previous caret position.
  if (!(_status.composing && _IsComposing())) {
    _UpdateUI(*context, _status);
  }

  // translate-ime (M4): keep asking while the server waits for a translation
  if (ok)
    _SetRefreshTimer(config.translate_pending);

  return TRUE;
}

// ---------------------------------------------------------------------------
// translate-ime (M4): the server cannot push, so while a reply says
// config.translate_pending=1 a thread timer asks again every 120 ms: an async
// edit session sends WEASEL_IPC_REFRESH and applies the reply like a key's
// (new candidates, or the commit of an Enter pressed too early).

namespace {

const UINT kRefreshIntervalMs = 120;
const int kRefreshMaxTicks = 250;  // ~30 s; the agent gives up after 10 s

// thread timers have no window; map the timer id back to its text service
std::mutex g_refreshMutex;
std::map<UINT_PTR, WeaselTSF*> g_refreshOwners;

class CRefreshEditSession : public CEditSession {
 public:
  CRefreshEditSession(com_ptr<WeaselTSF> pTextService,
                      com_ptr<ITfContext> pContext,
                      uint64_t gen)
      : CEditSession(pTextService, pContext), _gen(gen) {}
  STDMETHODIMP DoEditSession(TfEditCookie ec) {
    return _pTextService->_RefreshFromServer(ec, _pContext, _gen);
  }

 private:
  uint64_t _gen;
};

class CInputScopeEditSession : public CEditSession {
 public:
  CInputScopeEditSession(com_ptr<WeaselTSF> pTextService,
                         com_ptr<ITfContext> pContext)
      : CEditSession(pTextService, pContext) {}
  STDMETHODIMP DoEditSession(TfEditCookie ec) {
    _pTextService->_UpdatePasswordField(ec, _pContext);
    return S_OK;
  }
};

// GUID_PROP_INPUTSCOPE (InputScope.h only declares it)
const GUID kPropInputScope = {0x1713dd5a,
                              0x68e7,
                              0x4a5b,
                              {0x9a, 0xf6, 0x59, 0x2a, 0x59, 0x5c, 0x77, 0x8d}};

}  // namespace

void WeaselTSF::_SetRefreshTimer(bool on) {
  if (on) {
    _refreshTicks = 0;
    if (_refreshTimer)
      return;
    _refreshTimer = SetTimer(NULL, 0, kRefreshIntervalMs, _RefreshTimerProc);
    if (_refreshTimer) {
      AddRef();  // the timer keeps us alive until it is killed
      std::lock_guard<std::mutex> lock(g_refreshMutex);
      g_refreshOwners[_refreshTimer] = this;
    }
  } else {
    // Always bump generation so any already-queued async refresh edit session
    // is dropped even if the timer itself was already stopped.
    ++_refreshGen;
    _refreshQueued = false;
    if (_refreshTimer) {
      KillTimer(NULL, _refreshTimer);
      {
        std::lock_guard<std::mutex> lock(g_refreshMutex);
        g_refreshOwners.erase(_refreshTimer);
      }
      _refreshTimer = 0;
      Release();  // may delete this: nothing after it
    }
  }
}

void CALLBACK WeaselTSF::_RefreshTimerProc(HWND hwnd,
                                           UINT msg,
                                           UINT_PTR id,
                                           DWORD time) {
  WeaselTSF* owner = nullptr;
  {
    std::lock_guard<std::mutex> lock(g_refreshMutex);
    auto it = g_refreshOwners.find(id);
    if (it != g_refreshOwners.end())
      owner = it->second;
  }
  if (owner)
    owner->_OnRefreshTimer();
  else
    KillTimer(NULL, id);
}

void WeaselTSF::_OnRefreshTimer() {
  if (++_refreshTicks > kRefreshMaxTicks || _pEditSessionContext == nullptr) {
    _SetRefreshTimer(false);
    return;
  }
  // a key's reply is still waiting for its own edit session (applying it
  // would be overwritten by ours), or our previous session hasn't run yet
  if (_responseUnread || _refreshQueued)
    return;
  com_ptr<CRefreshEditSession> pEditSession;
  pEditSession.Attach(
      new CRefreshEditSession(this, _pEditSessionContext, _refreshGen));
  HRESULT hrSession = E_FAIL;
  HRESULT hr = _pEditSessionContext->RequestEditSession(
      _tfClientId, pEditSession, TF_ES_ASYNC | TF_ES_READWRITE, &hrSession);
  _refreshQueued = SUCCEEDED(hr) && hrSession == TF_S_ASYNC;
}

HRESULT WeaselTSF::_RefreshFromServer(TfEditCookie ec,
                                      com_ptr<ITfContext> pContext,
                                      uint64_t gen) {
  if (gen != _refreshGen || _responseUnread)
    return S_OK;
  _refreshQueued = false;
  if (!m_client.Refresh()) {  // no session, or an old server
    _SetRefreshTimer(false);
    return S_OK;
  }
  return _ApplyResponse(ec, pContext);
}

void WeaselTSF::_CheckInputScope() {
  if (_pTextEditSinkContext == nullptr) {
    if (_passwordField) {
      _passwordField = false;
      _passwordDirty = true;
    }
    return;
  }
  com_ptr<CInputScopeEditSession> pEditSession;
  pEditSession.Attach(new CInputScopeEditSession(this, _pTextEditSinkContext));
  HRESULT hrSession;
  _pTextEditSinkContext->RequestEditSession(
      _tfClientId, pEditSession, TF_ES_ASYNCDONTCARE | TF_ES_READ, &hrSession);
}

void WeaselTSF::_UpdatePasswordField(TfEditCookie ec,
                                     com_ptr<ITfContext> pContext) {
  bool password = false;
  com_ptr<ITfReadOnlyProperty> pProperty;
  com_ptr<ITfRange> pRange;
  if (SUCCEEDED(pContext->GetAppProperty(kPropInputScope, &pProperty)) &&
      pProperty != nullptr && SUCCEEDED(pContext->GetStart(ec, &pRange)) &&
      pRange != nullptr) {
    VARIANT var;
    VariantInit(&var);
    if (SUCCEEDED(pProperty->GetValue(ec, pRange, &var)) &&
        var.vt == VT_UNKNOWN && var.punkVal != nullptr) {
      com_ptr<ITfInputScope> pInputScope;
      if (SUCCEEDED(var.punkVal->QueryInterface(__uuidof(ITfInputScope),
                                                (void**)&pInputScope)) &&
          pInputScope != nullptr) {
        InputScope* scopes = NULL;
        UINT count = 0;
        if (SUCCEEDED(pInputScope->GetInputScopes(&scopes, &count)) && scopes) {
          for (UINT i = 0; i < count; ++i) {
            // IS_PASSWORD, IS_NUMERIC_PASSWORD, IS_NUMERIC_PIN,
            // IS_ALPHANUMERIC_PIN, IS_ALPHANUMERIC_PIN_SET
            const int s = (int)scopes[i];
            if (s == 31 || (s >= 63 && s <= 66))
              password = true;
          }
          CoTaskMemFree(scopes);
        }
      }
    }
    VariantClear(&var);
  }
  if (password != _passwordField) {
    _passwordField = password;
    _passwordDirty = true;
  }
}

#include "stdafx.h"
#include "SecurityAttribute.h"
#include <Sddl.h>
#include <string>
#include <vector>

#ifndef SDDL_ALL_APP_PACKAGES
#define SDDL_ALL_APP_PACKAGES TEXT("AC")
#endif

namespace {

std::wstring GetCurrentUserSidString() {
  HANDLE token = NULL;
  if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token))
    return std::wstring();
  DWORD len = 0;
  GetTokenInformation(token, TokenUser, NULL, 0, &len);
  std::wstring sid_str;
  if (len > 0) {
    std::vector<BYTE> buf(len);
    if (GetTokenInformation(token, TokenUser, buf.data(), len, &len)) {
      auto* user = reinterpret_cast<TOKEN_USER*>(buf.data());
      LPWSTR raw = NULL;
      if (ConvertSidToStringSidW(user->User.Sid, &raw) && raw) {
        sid_str = raw;
        LocalFree(raw);
      }
    }
  }
  CloseHandle(token);
  return sid_str;
}

}  // namespace

namespace weasel {

void SecurityAttribute::_Init() {
  // Privileges for the current user, SYSTEM, and UWP / AppContainer apps
  // (read/write only for AppContainers; no Everyone access).
  const std::wstring user_sid = GetCurrentUserSidString();
  std::wstring sddl = L"S:(ML;;NW;;;LW)D:(A;;FA;;;SY)";
  if (!user_sid.empty())
    sddl += L"(A;;FA;;;" + user_sid + L")";
  else
    sddl += L"(A;;FA;;;OW)";
  sddl += L"(A;;GRGW;;;AC)";

  ConvertStringSecurityDescriptorToSecurityDescriptorW(
      sddl.c_str(), SDDL_REVISION_1, &pd, NULL);
  sa.nLength = sizeof(SECURITY_ATTRIBUTES);
  sa.lpSecurityDescriptor = pd;
  sa.bInheritHandle = FALSE;
}

SECURITY_ATTRIBUTES* SecurityAttribute::get_attr() {
  return &sa;
}
};  // namespace weasel

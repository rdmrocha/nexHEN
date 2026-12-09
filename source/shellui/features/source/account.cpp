/*
Copyright (C) 2026 ItsJokerZz
Copyright (C) 2025 OnionHEN / LightningMods

This program is free software; you can redistribute it and/or modify it
under the terms of the GNU General Public License as published by the
Free Software Foundation; either version 3, or (at your option) any
later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with this program; see the file COPYING. If not, see
<http://www.gnu.org/licenses/>.
*/

#include "log.h"
#include "system.h"
#include "system_includes.h"

#include "mono_defs.h"
#include "mono_funcs.h"
#include "mono_helpers.h"
#include "mono_hooks.h"
#include "mono_utilities.h"

#include "core.h"

/* Offline account activation follows OnionHEN-NG (LightningMods): the
   foreground user's registry slot gets a generated account id, the "np"
   account type and the activated flags. */

#ifdef __PROSPERO__

namespace {
constexpr int kUserSlots = 16;
constexpr int kUserIdKey = 0x7800100, kUserIdKeyOther = 0x7940100;
constexpr int kAccountKey = 0x7800500, kAccountKeyOther = 0x7940500;
constexpr int kTypeKey = 0x780b007, kTypeKeyOther = 0x794b007;
constexpr int kFlagsKey = 0x7800800, kFlagsKeyOther = 0x7940800;
constexpr size_t kTypeSize = 17;
constexpr int kActivatedFlags = 4098;

struct AccountApi {
  int (*foreground_user)(int *);
  int (*user_name)(int, char *, size_t);
  int (*get_bin)(int, void *, size_t);
  int (*set_bin)(int, const void *, size_t);
  int (*set_str)(int, const char *, size_t);
  int (*set_int)(int, int);
};

struct Account {
  int slot = -1;
  uint64_t id = 0;
  std::string name;
};

template <typename T>
bool resolve(T &out, std::initializer_list<const char *> libraries,
             const char *name) {
  out = reinterpret_cast<T>(find_symbol(libraries, name));

  if (!out)
    hen_log(ERROR, "[Account] %s was not found", name);

  return out != nullptr;
}

const AccountApi *account_api() {
  static AccountApi api{};
  static int state = 0;

  if (!state) {
    bool ok = resolve(api.foreground_user, {"libSceUserService.sprx"},
                      "sceUserServiceGetForegroundUser");

    ok &= resolve(api.user_name, {"libSceUserService.sprx"},
                  "sceUserServiceGetUserName");
    ok &= resolve(api.get_bin, {"libSceRegMgr.sprx"}, "sceRegMgrGetBin");
    ok &= resolve(api.set_bin, {"libSceRegMgr.sprx"}, "sceRegMgrSetBin");
    ok &= resolve(api.set_str, {"libSceRegMgr.sprx"}, "sceRegMgrSetStr");
    ok &= resolve(api.set_int, {"libSceRegMgr.sprx"}, "sceRegMgrSetInt");

    state = ok ? 1 : -1;
  }

  return state > 0 ? &api : nullptr;
}

int user_key(int slot, int key, int other) {
  return slot < 1 || slot > kUserSlots ? other : (slot - 1) * 0x10000 + key;
}

/* Registry slots are 1..16; match the foreground user id exactly. */
bool foreground_account(const AccountApi &api, Account &out) {
  int user = -1;

  if (api.foreground_user(&user))
    return false;

  for (int slot = 1; slot <= kUserSlots; slot++) {
    int stored = -1;

    if (sceRegMgrGetInt_Hook(user_key(slot, kUserIdKey, kUserIdKeyOther),
                             &stored) ||
        stored != user)
      continue;

    char name[100]{};

    out.slot = slot;
    out.id = 0;

    if (api.get_bin(user_key(slot, kAccountKey, kAccountKeyOther), &out.id,
                    sizeof(out.id)))
      return false;

    if (!api.user_name(user, name, sizeof(name)))
      out.name = name;

    return true;
  }

  return false;
}

/* The same id OnionHEN-NG writes, so a user activated by either gets one id.
   The seed 0x5EAF00D / 0xCA7F00D is 0, kept as written there, and the bytes
   stay plain (signed) char so names outside ASCII hash the same way too. */
uint64_t generated_id(const std::string &name) {
  uint64_t id = 0x5EAF00D / 0xCA7F00D;

  for (char c : name)
    id = 0x100000001B3ULL * (id ^ c);

  return id;
}

std::string hex_id(uint64_t id) {
  char text[17];

  snprintf(text, sizeof(text), "%016llX", (unsigned long long)id);

  return text;
}
} // namespace

bool account_needs_activation() {
  const AccountApi *api = account_api();
  Account account;

  return api && foreground_account(*api, account) && !account.id;
}

std::string account_status_text() {
  const AccountApi *api = account_api();
  Account account;

  if (!api)
    return "Not available on this firmware";

  if (!foreground_account(*api, account))
    return "Could not read the current user's account";

  if (account.id)
    return "Activated   Account ID " + hex_id(account.id);

  return "Not activated, activate it offline for Remote Play and more";
}

void activate_account(MonoObject *element) {
  const AccountApi *api = account_api();
  Account account;

  if (!api) {
    report(element, "Not available on this firmware",
           "Account activation is not available on this firmware");
    return;
  }

  if (!foreground_account(*api, account)) {
    hen_log(ERROR, "[Account] The foreground user has no registry slot");
    report(element, "Could not read the current user's account",
           "Could not read the current user's account");
    return;
  }

  if (account.id) {
    report(element, ("Activated   Account ID " + hex_id(account.id)).c_str(),
           "This account is already activated");
    return;
  }

  if (account.name.empty()) {
    hen_log(ERROR, "[Account] The user name of slot %d could not be read",
            account.slot);
    report(element, "Could not read the user name",
           "Could not read the user name to activate the account");
    return;
  }

  uint64_t id = generated_id(account.name);
  char type[kTypeSize] = "np";
  int slot = account.slot;

  if (!id ||
      api->set_bin(user_key(slot, kAccountKey, kAccountKeyOther), &id,
                   sizeof(id)) ||
      api->set_str(user_key(slot, kTypeKey, kTypeKeyOther), type,
                   sizeof(type)) ||
      api->set_int(user_key(slot, kFlagsKey, kFlagsKeyOther),
                   kActivatedFlags)) {
    hen_log(ERROR, "[Account] Writing the activation of slot %d failed", slot);
    report(element, "Activation failed", "The account could not be activated");
    return;
  }

  hen_log(INFO, "[Account] Slot %d activated with id %016llX", slot,
          (unsigned long long)id);
  report(element, ("Activated   Account ID " + hex_id(id)).c_str(),
         "Account activated");
}

#endif

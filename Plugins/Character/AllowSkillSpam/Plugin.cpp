// Port of WARP's AllowSkillSpam (2026-02-19 path, step 3.3c). CGameMode::SendMsg(MM_USE_SKILL) builds
// CZ_USE_SKILL2 and stores the target in g_session.m_monsterInfoActorId only for skill 0x5D (Monster
// Information); in the exe that is a CMOVZ at 0xCF886F. WARP turns it into an unconditional MOV. SendMsg is a
// huge switch, so instead of copying it this plugin hooks CConnection::Send, which that case calls right after
// the store, and records the target of every CZ_USE_SKILL2 packet. CZ_USE_SKILL2 has no other sender.
#include "RoPlugin.h"

#include "Client/Session/Session.h"
#include "Network/Connection/Connection.h"
#include "Network/Packets/PacketId.h"

#include <cstdint>
#include <cstring>

namespace {
  constexpr const char* kName = "AllowSkillSpam";
  constexpr int kUseSkillSize = 10;  // id, level, skill, target

  bool (CConnection::*g_send)(int, const void*);

  struct ConnectionHook : CConnection {
    bool SendDetour(int bytes, const void* data) {
      if (bytes == kUseSkillSize && *static_cast<const std::uint16_t*>(data) == ID_CZ_USE_SKILL2) {
        std::uint32_t target;
        std::memcpy(&target, static_cast<const unsigned char*>(data) + 6, sizeof(target));
        g_session.m_monsterInfoActorId = target;
      }
      return (this->*g_send)(bytes, data);
    }
  };
}

RO_PLUGIN_EXPORT bool RoPlugin_Init(const RoHostApi* host) {
  return ro::Hook(host, &CConnection::Send, &ConnectionHook::SendDetour, g_send, kName);
}

// Port of WARP's AllowSkillSpam (2026-02-19 path, step 3.3c). CGameMode::SendMsg(MM_USE_SKILL) builds
// CZ_USE_SKILL2 and stores the target in g_session.m_monsterInfoActorId only for skill 0x5D (Monster
// Information); in the exe that is a CMOVZ at 0xCF886F. WARP turns it into an unconditional MOV. SendMsg is a
// huge switch, so instead of copying it this plugin hooks CConnection::Send, which that case calls right after
// the store, and records the target of every CZ_USE_SKILL2 packet. CZ_USE_SKILL2 has no other sender.
#include "RoPlugin.h"

#include "Client/Session/Session.h"
#include "Network/Connection/Connection.h"
#include "Network/Packets/PacketId.h"
#include "Network/Packets/UseSkillPacket.h"

namespace {
  constexpr const char* kName = "AllowSkillSpam";

  bool (CConnection::*g_send)(int, const void*);

  struct ConnectionHook : CConnection {
    bool SendDetour(int bytes, const void* data) {
      const auto* packet = static_cast<const PACKET_CZ_USE_SKILL2*>(data);
      if (bytes == sizeof(PACKET_CZ_USE_SKILL2) && packet->packetType == ID_CZ_USE_SKILL2) {
        g_session.m_monsterInfoActorId = packet->targetId;
      }
      return (this->*g_send)(bytes, data);
    }
  };
}

RO_PLUGIN_EXPORT bool RoPlugin_Init(const RoHostApi* host) {
  return ro::Hook(host, &CConnection::Send, &ConnectionHook::SendDetour, g_send, kName);
}

// Zrzut stanu przeszkod: gracz, ktory dolaczyl pozniej, wczytal gre po smierci albo dociagnal podpoziom,
// dostaje aktualny stan drzwi, okien, kryjowek, skrzyn, barykad i blokad.
//
//   Proszacy --Request--------------> Partner
//   Proszacy <--Begin, stany..., End-- Partner
//   Proszacy --zniszczenia, w ktorych jest dalej--> Partner
//
// Gdy obaj wczytali gre naraz, najpierw dostaje dane Klient. Inaczej zamieniliby sie stanami.
//
// Kontrola (Audit): co sekunde Host przypomina stan kilkunastu nieruszanych obiektow. Klient poprawia tylko te,
// ktore sie roznia, wiec kazdy rozjazd znika sam, a nie dopiero po ponownym wczytaniu gry.
#include "WorldSync.hpp"
#include "../common/FnvHash.hpp"
#include "../common/Logger.hpp"
#include "TextEntry.hpp"

#include <algorithm>
#include <cstring>

namespace o2coop {

namespace {
constexpr uint16_t kAbortedCount  = 0xFFFF;
constexpr int      kStatesPerStep = 16;
constexpr float    kStepSeconds   = 0.05f;
constexpr size_t   kMaxPending    = 48; // zrzut nie moze opozniac biezacych zdarzen
constexpr int      kAuditStates   = 14;
constexpr float    kAuditSeconds  = 1.0f;
}

net::PacketDoorEvent WorldSync::MakeDoorEvent(uint64_t hash, const TrackedDoor& td) {
    net::PacketDoorEvent ev{};
    ev.actorHash         = hash;
    ev.doorState         = td.doorState;
    ev.doorBreakState    = td.doorBreakState;
    ev.flags             = td.flags;
    ev.openRatio         = td.openRatio;
    ev.targetOpenRatio   = td.targetOpenRatio;
    ev.lockedRatio       = td.lockedRatio;
    ev.targetLockedRatio = td.targetLockedRatio;
    ev.doorMeshPitch     = td.doorMeshRot.Pitch;
    ev.doorMeshYaw       = td.doorMeshRot.Yaw;
    ev.doorMeshRoll      = td.doorMeshRot.Roll;
    ev.lockAPitch        = td.lockARot.Pitch;
    ev.lockAYaw          = td.lockARot.Yaw;
    ev.lockARoll         = td.lockARot.Roll;
    ev.lockATransX       = td.lockATrans.X;
    ev.lockATransY       = td.lockATrans.Y;
    ev.lockATransZ       = td.lockATrans.Z;
    ev.lockBPitch        = td.lockBRot.Pitch;
    ev.lockBYaw          = td.lockBRot.Yaw;
    ev.lockBRoll         = td.lockBRot.Roll;
    ev.lockBTransX       = td.lockBTrans.X;
    ev.lockBTransY       = td.lockBTrans.Y;
    ev.lockBTransZ       = td.lockBTrans.Z;
    ev.lockCPitch        = td.lockCRot.Pitch;
    ev.lockCYaw          = td.lockCRot.Yaw;
    ev.lockCRoll         = td.lockCRot.Roll;
    ev.lockCTransX       = td.lockCTrans.X;
    ev.lockCTransY       = td.lockCTrans.Y;
    ev.lockCTransZ       = td.lockCTrans.Z;
    return ev;
}

net::PacketWindowEvent WorldSync::MakeWindowEvent(uint64_t hash, const TrackedWindow& tw) {
    net::PacketWindowEvent ev{};
    ev.actorHash       = hash;
    ev.isBasement      = tw.isBasement ? 1 : 0;
    ev.windowState     = tw.windowState;
    ev.flags           = tw.flags;
    ev.openRatio       = tw.openRatio;
    ev.targetOpenRatio = tw.targetOpenRatio;
    ev.meshTransX      = tw.meshTrans.X;
    ev.meshTransY      = tw.meshTrans.Y;
    ev.meshTransZ      = tw.meshTrans.Z;
    ev.meshRotPitch    = tw.meshRot.Pitch;
    ev.meshRotYaw      = tw.meshRot.Yaw;
    ev.meshRotRoll     = tw.meshRot.Roll;
    return ev;
}

net::PacketHidePropEvent WorldSync::MakeHidePropEvent(uint64_t hash, const TrackedHideProp& hp) {
    net::PacketHidePropEvent ev{};
    ev.actorHash = hash;
    ev.propType  = hp.propType;
    ev.flags     = hp.flags;
    ev.valA      = hp.valA;
    ev.valB      = hp.valB;
    ev.rotA      = hp.rotA;
    ev.rotB      = hp.rotB;
    ev.rotC      = hp.rotC;
    ev.transX    = hp.trans.X;
    ev.transY    = hp.trans.Y;
    ev.transZ    = hp.trans.Z;
    return ev;
}

net::PacketPushableEvent WorldSync::MakePushableEvent(uint64_t hash, const TrackedPushable& tp) {
    net::PacketPushableEvent ev{};
    ev.actorHash = hash;
    ev.posX      = tp.pos.X;
    ev.posY      = tp.pos.Y;
    ev.posZ      = tp.pos.Z;
    ev.yawURU    = tp.yawURU;
    ev.dispX     = tp.disp.X;
    ev.dispY     = tp.disp.Y;
    ev.dispZ     = tp.disp.Z;
    ev.flags     = tp.flags;
    return ev;
}

net::PacketWorldObjectEvent WorldSync::MakeWorldObjectEvent(uint64_t hash, const TrackedSimpleObj& so) {
    net::PacketWorldObjectEvent ev{};
    ev.actorHash        = hash;
    ev.kind             = so.kind;
    ev.intState         = so.intState;
    ev.extraFlags       = so.extraFlags;
    ev.hasPropTransform = so.hasProp ? 1 : 0;
    ev.propPosX         = so.propPos.X;
    ev.propPosY         = so.propPos.Y;
    ev.propPosZ         = so.propPos.Z;
    ev.propPitch        = so.propRot.Pitch;
    ev.propYaw          = so.propRot.Yaw;
    ev.propRoll         = so.propRot.Roll;
    return ev;
}

bool WorldSync::SendTrackedState(net::UdpTransport& net, net::PacketType type, uint64_t hash, net::StateMode mode) {
    auto send = [&](const auto& map, auto make) {
        const auto it = map.find(hash);
        if (it == map.end()) return false;
        auto ev = make(hash, it->second);
        ev.stamp.mode = mode;
        ev.stamp.rev  = mode == net::StateMode::Live ? m_ledger.Bump(hash, m_worldTime) : m_ledger.Rev(hash);
        net.QueueReliable(type, &ev, sizeof(ev));
        return true;
    };
    switch (type) {
        case net::PacketType::DoorEvent:        return send(m_doors, &WorldSync::MakeDoorEvent);
        case net::PacketType::WindowEvent:      return send(m_windows, &WorldSync::MakeWindowEvent);
        case net::PacketType::HidePropEvent:    return send(m_hideProps, &WorldSync::MakeHidePropEvent);
        case net::PacketType::PushableEvent:    return send(m_pushables, &WorldSync::MakePushableEvent);
        case net::PacketType::WorldObjectEvent: return send(m_worldObjects, &WorldSync::MakeWorldObjectEvent);
        default: return false;
    }
}

bool WorldSync::AdmitRemoteState(net::PacketType type, uint64_t hash, const net::StateStamp& stamp,
                                 sync_policy::Merge merge, bool partnerHolds) {
    using sync_policy::Merge;
    // A snapshot of another level is ignored as a whole. The next request brings a correct one.
    if (m_resyncRx.active && !m_resyncRx.valid) return false;

    if (stamp.mode == net::StateMode::Audit) {
        if (m_isHost || !m_auditValid || m_resyncWanted || m_resyncRx.active || !m_ledger.Quiet(hash, m_worldTime)) return false;
        if (merge == Merge::Skip) {
            m_ledger.Outrank(hash, stamp.rev);
            return false;
        }
        if (!m_ledger.AllowFix(hash)) return false;
        O2_LOG_INFO("WorldSync: [AUDIT] rozjazd obiektu typ=%u hash=0x%llX -> %s", static_cast<unsigned>(type),
                    static_cast<unsigned long long>(hash), merge == Merge::Apply ? "poprawiam" : "odsylam swoj stan");
    } else if (stamp.mode == net::StateMode::Resync) {
        if (!m_resyncRx.active) return false;
        if (merge == Merge::Skip) {
            m_ledger.Outrank(hash, stamp.rev);
            return false;
        }
        if (merge == Merge::Apply) ++m_resyncRx.applied;
    } else if (merge == Merge::SendBack && !m_ledger.AllowFix(hash)) {
        return false; // zniszczenia sie nie cofaja, ale nie odsylamy ich w nieskonczonosc
    }

    if (merge == Merge::SendBack) {
        m_ledger.Outrank(hash, stamp.rev);
        m_resyncSendBack.push_back({ type, hash });
        return false;
    }
    const bool authoritative = stamp.mode != net::StateMode::Live;
    switch (m_ledger.OnRemote(hash, stamp.rev, m_isHost, partnerHolds || authoritative, m_worldTime)) {
        case ObjectLedger::Verdict::Apply:  return true;
        case ObjectLedger::Verdict::Reject: m_resyncSendBack.push_back({ type, hash }); return false;
        default:                            return false;
    }
}

std::vector<WorldSync::ResyncItem> WorldSync::CollectSnapshotItems() const {
    std::vector<ResyncItem> items;
    items.reserve(m_doors.size() + m_windows.size() + m_hideProps.size() + m_pushables.size() + 16);
    for (const auto& [hash, so] : m_worldObjects)
        if (sync_policy::InSnapshot(so.kind)) items.push_back({ net::PacketType::WorldObjectEvent, hash });
    for (const auto& [hash, td] : m_doors)     items.push_back({ net::PacketType::DoorEvent, hash });
    for (const auto& [hash, tw] : m_windows)   items.push_back({ net::PacketType::WindowEvent, hash });
    for (const auto& [hash, hp] : m_hideProps) items.push_back({ net::PacketType::HidePropEvent, hash });
    for (const auto& [hash, tp] : m_pushables) items.push_back({ net::PacketType::PushableEvent, hash });
    return items;
}

void WorldSync::TickAudit(ue3::Reflection& refl, net::UdpTransport& net, float deltaTime) {
    if (!net.IsHost() || m_resyncTx.active || m_resyncRx.active || m_resyncWanted ||
        m_scannedEpoch != m_mapEpoch || m_postLoadGrace > 0.0f) return;
    m_auditTimer -= deltaTime;
    if (m_auditTimer > 0.0f) return;
    m_auditTimer = kAuditSeconds;
    if (net.QueuedReliable() > 4) return;

    if (m_auditNext >= m_auditItems.size()) {
        m_auditItems = CollectSnapshotItems();
        m_auditNext  = 0;
        if (m_auditItems.empty()) return;
    }
    const std::string checkpoint = GetCurrentCheckpointName(refl);
    if (checkpoint.empty()) return;
    net::PacketWorldResync mark{};
    mark.phase = net::ResyncPhase::Audit;
    text::CopyUtf8(mark.checkpointName, checkpoint);
    net.QueueReliable(net::PacketType::WorldResync, &mark, sizeof(mark));
    for (int sent = 0; sent < kAuditStates && m_auditNext < m_auditItems.size(); ) {
        const auto item = m_auditItems[m_auditNext++];
        if (m_ledger.Quiet(item.hash, m_worldTime) && SendTrackedState(net, item.type, item.hash, net::StateMode::Audit)) ++sent;
    }
}

void WorldSync::RequestResync(float delay) {
    m_resyncWanted = true;
    m_resyncTimer  = delay;
}

void WorldSync::BeginResyncSession(bool isHost) {
    m_isHost     = isHost;
    m_auditValid = false;
    m_auditTimer = 3.0f;
    m_ledger.Clear();
    m_enemyClock.Reset();
    m_pendingEnemyAnims.clear();
    for (auto& [id, rt] : m_remoteEnemies) rt.track.Clear();
    m_resyncTx = {};
    m_resyncRx = {};
    m_resyncSendBack.clear();
    m_resyncResult = -1;
    m_resyncWanted = !isHost;
    m_resyncTimer  = 0.5f;
}

void WorldSync::OnResyncPacket(ue3::Reflection& refl, net::UdpTransport& net,
                               const net::PacketWorldResync& pkt, bool busy) {
    auto answer = [&](net::ResyncPhase phase, uint16_t count = 0) {
        net::PacketWorldResync out{};
        out.phase     = phase;
        out.requestId = pkt.requestId;
        out.count     = count;
        net.QueueReliable(net::PacketType::WorldResync, &out, sizeof(out));
    };

    switch (pkt.phase) {
        case net::ResyncPhase::Request: {
            const bool clientFirst = !net.IsHost() && m_resyncWanted;
            if (busy || clientFirst || m_scannedEpoch != m_mapEpoch || m_postLoadGrace > 0.0f || pkt.checkpointName[0] == '\0' ||
                GetCurrentCheckpointName(refl) != pkt.checkpointName) {
                answer(net::ResyncPhase::Refused);
                return;
            }
            m_resyncTx = {};
            m_resyncTx.active = true;
            m_resyncTx.id     = pkt.requestId;
            m_resyncTx.items  = CollectSnapshotItems();
            answer(net::ResyncPhase::Begin);
            O2_LOG_INFO("WorldSync: [TX RESYNC] #%u obiekty=%zu", pkt.requestId, m_resyncTx.items.size());
            break;
        }
        case net::ResyncPhase::Begin:
            m_resyncRx = {};
            m_resyncRx.active = true;
            m_resyncRx.valid  = !busy && m_resyncWanted && pkt.requestId == m_resyncRequestId;
            m_resyncTimer = 15.0f; // powtorz tylko wtedy, gdy zrzut utknie
            break;
        case net::ResyncPhase::End: {
            if (!m_resyncRx.active) return;
            m_resyncRx.active = false;
            if (!m_resyncRx.valid || busy || pkt.count == kAbortedCount) {
                RequestResync(1.5f); // zdarzenia odebrane w trakcie zrzutu zostaly pominiete
                return;
            }
            m_resyncWanted   = false;
            m_resyncLastDone = m_worldTime;
            m_resyncResult   = m_resyncRx.applied;
            O2_LOG_INFO("WorldSync: [RX RESYNC] #%u otrzymano=%u poprawiono=%d odeslano=%zu",
                        pkt.requestId, pkt.count, m_resyncRx.applied, m_resyncSendBack.size());
            break;
        }
        case net::ResyncPhase::Refused:
            if (pkt.requestId == m_resyncRequestId && m_resyncWanted) m_resyncTimer = 5.0f;
            break;
        case net::ResyncPhase::Audit:
            m_auditValid = !busy && !m_isHost && m_scannedEpoch == m_mapEpoch && m_postLoadGrace <= 0.0f &&
                           pkt.checkpointName[0] != '\0' && GetCurrentCheckpointName(refl) == pkt.checkpointName;
            break;
        default: break;
    }
}

void WorldSync::TickResync(ue3::Reflection& refl, net::UdpTransport& net, float deltaTime) {
    if (m_resyncTx.active) {
        auto finish = [&](uint16_t count) {
            net::PacketWorldResync end{};
            end.phase     = net::ResyncPhase::End;
            end.requestId = m_resyncTx.id;
            end.count     = count;
            net.QueueReliable(net::PacketType::WorldResync, &end, sizeof(end));
            m_resyncTx = {};
        };
        m_resyncDripTimer -= deltaTime;
        if (m_resyncTx.aborted) {
            finish(kAbortedCount);
        } else if (m_resyncDripTimer <= 0.0f) {
            m_resyncDripTimer = kStepSeconds;
            auto& tx = m_resyncTx;
            for (int i = 0; i < kStatesPerStep && net.QueuedReliable() < kMaxPending; ++i) {
                if (tx.next < tx.items.size()) {
                    const auto item = tx.items[tx.next++];
                    if (SendTrackedState(net, item.type, item.hash, net::StateMode::Resync)) ++tx.sent;
                } else {
                    finish(static_cast<uint16_t>(std::min<int>(tx.sent, kAbortedCount - 1)));
                    break;
                }
            }
        }
    }

    for (const auto& item : m_resyncSendBack) SendTrackedState(net, item.type, item.hash, net::StateMode::Live);
    m_resyncSendBack.clear();
    TickAudit(refl, net, deltaTime);

    if (!m_resyncWanted || m_scannedEpoch != m_mapEpoch || m_postLoadGrace > 0.0f) return;
    m_resyncTimer -= deltaTime;
    if (m_resyncTimer > 0.0f) return;
    m_resyncTimer = 6.0f;
    const std::string checkpoint = GetCurrentCheckpointName(refl);
    if (checkpoint.empty()) return;
    net::PacketWorldResync request{};
    request.requestId = ++m_resyncRequestId;
    text::CopyUtf8(request.checkpointName, checkpoint);
    net.QueueReliable(net::PacketType::WorldResync, &request, sizeof(request));
}

} // namespace o2coop

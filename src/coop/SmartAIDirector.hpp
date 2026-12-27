#pragma once
#include "../ue3/UE3Types.hpp"
#include "Packets.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace o2coop {

// ============================================================================
// SMART 2-PLAYER CO-OP AI DIRECTOR (Host-Authoritative Dual-Player Aggro Brain)
// ============================================================================
// Zapewnia inteligentne polowanie wrogow Outlast 2 na OBU graczy (Host = 1, Klient = 2):
// - Realistyczna percepcja sluchowa i wzrokowa (sprint, chod, kucanie, czolganie, kamera/NV, rany, stożek widzenia)
// - Respektowanie ukrywania sie (szafy, beczki, lozka) + pamiec ostatniej widzianej pozycji (LKP 5.0s)
// - Histereza celu (+28% bonus + okno 2.5s) -> zero nerwowego skakania miedzy graczami, z natychmiastowym
//   przelaczeniem awaryjnym gdy drugi gracz podbiegnie wrogowi pod sam nos (<2.6m)
// - Koordynacja watahy (Pack Split): gdy w okolicy jest 2+ wrogow i jeden goni Hosta,
//   drugi otrzymuje silny bonus flankowania (+55%) na Klienta (i odwrotnie), wiec wrogowie naturalnie
//   dziela sie miedzy obu graczy!
// - Czysty modul bez zaleznosci od pamieci UE3 -> w 100% pokryty testami jednostkowymi!

enum SmartAITarget : uint8_t {
    AI_TARGET_NONE   = 0,
    AI_TARGET_HOST   = 1,
    AI_TARGET_CLIENT = 2
};

enum SmartAIMode : uint8_t {
    AI_MODE_PATROL          = 0,
    AI_MODE_CHASE_HOST      = 1,
    AI_MODE_CHASE_CLIENT    = 2,
    AI_MODE_INVESTIGATE_LKP = 3
};

struct AIPlayerSensor {
    bool         valid       = false;
    ue3::FVector pos{};
    float        speed2D     = 0.0f;
    uint16_t     moveFlags   = net::MF_None;
    uint8_t      camFlags    = net::CF_None;
    bool         nativeSight = false; // Dla Hosta: OLAISightComponent::CanSeeTarget
};

struct SmartEnemyBrain {
    uint8_t      targetPlayer       = AI_TARGET_NONE; // 0=None, 1=Host, 2=Client
    uint8_t      mode               = AI_MODE_PATROL;
    float        threatHost         = 0.0f;
    float        threatClient       = 0.0f;
    float        switchLockUntil    = 0.0f;
    bool         hasClientLkp       = false;
    ue3::FVector clientLkpPos{};
    float        clientLkpUntil     = 0.0f;
    float        clientLastSeenAt   = -100.0f;
    bool         wasClientVisible   = false;

    // Telegraphed melee combat przeciwko Klientowi (daje uczciwy czas reakcji na unik!)
    bool         windupActive       = false;
    float        windupHitAt        = 0.0f;
    float        attackCooldownUntil = 0.0f;

    // Timery komend sterowania OLBot (zapobiegaja spamowi ProcessEvent)
    bool         ignoringHost       = false;
    float        lastMoveCmdAt      = -10.0f;
    float        lastDisturbAt      = -10.0f;
    float        noticed            = 0.0f; // jak dlugo wrog widzi Klienta, zanim zareaguje

    // Koniec poscigu za konkretnym graczem. Spostrzezenie i przerwa miedzy ciosami zostaja.
    void DropTarget() {
        const SmartEnemyBrain old = *this;
        *this = {};
        attackCooldownUntil = old.attackCooldownUntil;
        lastDisturbAt       = old.lastDisturbAt;
        noticed             = old.noticed;
    }
};

struct SmartAIDecision {
    uint8_t      targetPlayer    = AI_TARGET_NONE;
    uint8_t      mode            = AI_MODE_PATROL;
    float        threatHost      = 0.0f;
    float        threatClient    = 0.0f;
    ue3::FVector moveGoal{};
    bool         hasMoveGoal     = false;
    bool         urgentChase     = false; // true = aktywny poscig sprintem, false = spokojniejsze sprawdzanie LKP
    bool         targetSwitched  = false;
};

class SmartAIDirector {
public:
    // Silnik gry daje wrogom wzrok tylko na gracza Hosta. true = wrog zauwazyl Klienta i ma isc to sprawdzic.
    static bool ShouldAlert(SmartEnemyBrain& brain, float threat, bool clearSight, float dt, float now) {
        if (!clearSight || threat < 0.30f) {
            brain.noticed = std::max(0.0f, brain.noticed - dt * 0.5f);
            return false;
        }
        brain.noticed = std::min(brain.noticed + dt * std::clamp(threat / 0.6f, 0.5f, 2.0f), 1.5f);
        if (brain.noticed < 0.5f || now - brain.lastDisturbAt < 3.0f) return false;
        brain.lastDisturbAt = now;
        return true;
    }

    static float ComputePlayerThreat(const ue3::FVector& enemyPos, float enemyYawRad,
                                     const AIPlayerSensor& p, bool sawEnterHideRecently) {
        if (!p.valid) return 0.0f;
        if (p.moveFlags & net::MF_Dead) return 0.0f;
        if (std::fabs(p.pos.Z - 1985.0f) < 5.0f) return 0.0f;

        bool hiding = (p.moveFlags & net::MF_Hiding) != 0;
        if (hiding && !sawEnterHideRecently) return 0.0f;

        float dx   = p.pos.X - enemyPos.X;
        float dy   = p.pos.Y - enemyPos.Y;
        float dz   = std::fabs(p.pos.Z - enemyPos.Z);
        float dist = std::sqrt(dx * dx + dy * dy + dz * dz);

        if (dz > 380.0f || dist > 2800.0f) return 0.0f;

        bool sprinting = ((p.moveFlags & net::MF_Sprinting) != 0) || (p.speed2D > 300.0f);
        bool crawling  = (p.moveFlags & net::MF_Crawling) != 0;
        bool crouching = (p.moveFlags & net::MF_Crouching) != 0;
        bool moving    = (p.speed2D > 55.0f);

        // Promien wykrywania i mnoznik zagrozenia w zaleznosci od halasu i postawy
        float detectRadius = 1100.0f;
        float postureMult  = 1.0f;
        if (hiding) {
            // Wrog widzial wejscie do kryjowki z bliska -> moze podejsc i sprawdzic miejsce!
            detectRadius = 720.0f;
            postureMult  = 0.65f;
        } else if (sprinting) {
            detectRadius = 2300.0f;
            postureMult  = 2.15f;
        } else if (crawling) {
            detectRadius = 360.0f;
            postureMult  = 0.38f;
        } else if (crouching) {
            detectRadius = moving ? 620.0f : 480.0f;
            postureMult  = moving ? 0.58f : 0.45f;
        } else if (moving) {
            detectRadius = 1450.0f;
            postureMult  = 1.28f;
        }

        // Natywny wzrok (dla Hosta) zawsze potwierdza wykrycie nawet dalej
        if (dist > detectRadius && !p.nativeSight) return 0.0f;

        // Stozek widzenia wroga (przod x1.35, boki x1.0, plecy x0.65 chyba ze sprint/bardzo blisko)
        float dist2D = std::hypot(dx, dy);
        float coneMult = 1.0f;
        if (dist2D > 20.0f) {
            float fx = std::cos(enemyYawRad);
            float fy = std::sin(enemyYawRad);
            float cosAng = (dx * fx + dy * fy) / dist2D;
            if (cosAng > 0.50f)       coneMult = 1.35f;
            else if (cosAng > -0.10f) coneMult = 1.00f;
            else                      coneMult = (sprinting || dist < 350.0f) ? 0.95f : 0.62f;
        }

        // Krzywa odleglosci + kara za inne pietro (|dz| > 180 cm)
        float baseScore = 1000.0f / (dist + 180.0f);
        float floorMult = (dz > 180.0f) ? 0.45f : 1.0f;

        // Kamera / noktowizor / krwawienie
        float extraMult = 1.0f;
        if (p.camFlags & net::CF_Raised)   extraMult *= 1.10f;
        if (p.moveFlags & net::MF_Injured) extraMult *= 1.15f;

        // Korekta na podstawie prawdziwego wzroku OLBot dla Hosta
        if (p.nativeSight) {
            extraMult *= 1.25f;
        } else if (dist > 550.0f && !sprinting) {
            // Bez bezposredniego wzroku z daleka szanse spadaja (latwiejsze zgubienie za sciana)
            extraMult *= 0.80f;
        }

        return baseScore * postureMult * coneMult * floorMult * extraMult;
    }

    static SmartAIDecision EvaluateEnemy(SmartEnemyBrain& brain,
                                         const ue3::FVector& enemyPos,
                                         float enemyYawRad,
                                         const AIPlayerSensor& host,
                                         const AIPlayerSensor& client,
                                         int othersTargetingHost,
                                         int othersTargetingClient,
                                         float worldTime) {
        SmartAIDecision out{};

        // Czy wrog widzial Klienta tuz przed wejsciem do kryjowki (< 2.5s temu w zasiegu 7m)?
        bool clientHiding = client.valid && ((client.moveFlags & net::MF_Hiding) != 0);
        bool sawClientHide = clientHiding && brain.wasClientVisible &&
                             ((worldTime - brain.clientLastSeenAt) < 2.5f) &&
                             (enemyPos.Dist(client.pos) < 720.0f);

        float rawHost   = ComputePlayerThreat(enemyPos, enemyYawRad, host, false);
        float rawClient = ComputePlayerThreat(enemyPos, enemyYawRad, client, sawClientHide);

        // Aktualizacja pamieci LKP Klienta (Last Known Position)
        if (rawClient > 0.18f && !clientHiding) {
            brain.hasClientLkp     = true;
            brain.clientLkpPos     = client.pos;
            brain.clientLkpUntil   = worldTime + 5.0f;
            brain.clientLastSeenAt = worldTime;
            brain.wasClientVisible = true;
        } else if (!clientHiding) {
            brain.wasClientVisible = false;
        }

        // Histereza celu (+28% premii dla obecnego celu)
        float effHost   = rawHost;
        float effClient = rawClient;
        if (brain.targetPlayer == AI_TARGET_HOST   && effHost   > 0.0f) effHost   *= 1.28f;
        if (brain.targetPlayer == AI_TARGET_CLIENT && effClient > 0.0f) effClient *= 1.28f;

        // Koordynacja watahy (Pack Split): jesli inny wrog goni juz jednego gracza,
        // ten wrog dostaje +55% premii za oskrzydlenie i atak na DRUGIEGO gracza!
        if (othersTargetingHost > othersTargetingClient && effClient > 0.14f) {
            effClient *= 1.55f;
        } else if (othersTargetingClient > othersTargetingHost && effHost > 0.14f) {
            effHost *= 1.55f;
        }

        // Minimalny prog aggro (ponizej tego wrog patroluje lub sprawdza LKP)
        constexpr float kAggroThreshold = 0.22f;

        uint8_t desired = AI_TARGET_NONE;
        if (effHost >= kAggroThreshold || effClient >= kAggroThreshold) {
            desired = (effClient > effHost) ? AI_TARGET_CLIENT : AI_TARGET_HOST;
        }

        // Blokada szybkiego przeskakiwania celu (2.5s), z wyjatkiem:
        // - stary cel zniknal / schowal sie / zginal (eff == 0)
        // - albo drugi gracz wbiegl wrogowi prosto w twarz (< 260 cm) gdy stary cel jest daleko (> 550 cm)!
        uint8_t prevTarget = brain.targetPlayer;
        if (desired != prevTarget && prevTarget != AI_TARGET_NONE && worldTime < brain.switchLockUntil) {
            float prevEff = (prevTarget == AI_TARGET_HOST) ? effHost : effClient;
            bool emergencySwitch = false;
            if (prevEff < kAggroThreshold * 0.65f) {
                emergencySwitch = true;
            } else if (desired == AI_TARGET_CLIENT && client.valid && host.valid) {
                if (enemyPos.Dist(client.pos) < 260.0f && enemyPos.Dist(host.pos) > 550.0f) emergencySwitch = true;
            } else if (desired == AI_TARGET_HOST && host.valid && client.valid) {
                if (enemyPos.Dist(host.pos) < 260.0f && enemyPos.Dist(client.pos) > 550.0f) emergencySwitch = true;
            }
            if (!emergencySwitch) {
                desired = prevTarget;
            }
        }

        // Jesli nie ma aktywnego aggro, ale wrog pamieta LKP Klienta sprzed < 5s -> idzie sprawdzic ostatnie miejsce!
        uint8_t mode = AI_MODE_PATROL;
        if (desired == AI_TARGET_HOST) {
            mode = AI_MODE_CHASE_HOST;
            out.moveGoal    = host.pos;
            out.hasMoveGoal = host.valid;
            out.urgentChase = (rawHost >= 0.45f);
        } else if (desired == AI_TARGET_CLIENT) {
            mode = AI_MODE_CHASE_CLIENT;
            out.moveGoal    = client.pos;
            out.hasMoveGoal = client.valid;
            out.urgentChase = (rawClient >= 0.45f) && !clientHiding;
        } else if (brain.hasClientLkp && worldTime < brain.clientLkpUntil) {
            float lkpDist = enemyPos.Dist(brain.clientLkpPos);
            if (lkpDist > 120.0f && lkpDist < 2200.0f) {
                desired         = AI_TARGET_CLIENT;
                mode            = AI_MODE_INVESTIGATE_LKP;
                out.moveGoal    = brain.clientLkpPos;
                out.hasMoveGoal = true;
                out.urgentChase = false;
            } else {
                // Dotarl na miejsce LKP i nikogo nie ma -> wygasza pamiec
                brain.hasClientLkp = false;
            }
        }

        if (desired != prevTarget) {
            brain.switchLockUntil = worldTime + 2.5f;
            out.targetSwitched    = true;
            if (desired != AI_TARGET_CLIENT) {
                brain.windupActive = false;
            }
        }

        brain.targetPlayer = desired;
        brain.mode         = mode;
        brain.threatHost   = rawHost;
        brain.threatClient = rawClient;

        out.targetPlayer = desired;
        out.mode         = mode;
        out.threatHost   = rawHost;
        out.threatClient = rawClient;
        return out;
    }

    // Sprawdza, czy lokalna funkcja obrazen od wroga powinna zostac ZABLOKOWANA (100% izolacja obrazen 2P!):
    // - Klient: blokuje WSZYSTKIE lokalne obrazenia od zsynchronizowanych wrogow, dopoki nie sa wywolane
    //   przez autoryzowany pakiet EnemyDamageClient (applyingRemoteEnemyDamage == true).
    // - Host: blokuje obrazenia od wroga, ktorego aktywnym celem Smart AI jest Klient (targetPlayer == 2).
    static bool ShouldBlockEnemyDamage(bool isHost, uint8_t enemyTargetPlayer, bool applyingRemoteEnemyDamage) {
        if (!isHost) {
            return !applyingRemoteEnemyDamage;
        }
        return (enemyTargetPlayer == AI_TARGET_CLIENT);
    }
};

} // namespace o2coop

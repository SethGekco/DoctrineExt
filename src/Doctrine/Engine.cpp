#include "Doctrine/Engine.h"
#include "Doctrine/Config.h"
#include "Doctrine/Observations.h"
#include "Doctrine/Teams.h"
#include "Doctrine/LaneTracker.h"
#include "Doctrine/DeathZones.h"
#include "Doctrine/AITriggerDifficulty.h"
#include "Doctrine/OrderAudit.h"
#include "Doctrine/Deploy.h"
#include "Doctrine/GarrisonFire.h"

#include <HouseClass.h>
#include <TechnoClass.h>
#include <Fundamentals.h>
#include <Utilities/Debug.h>
#include <Utilities/Macro.h>

#include <algorithm>
#include <map>
#include <set>
#include <vector>

// One DoctrineExt step of the house tick; under DebugOrders, OrderAudit credits it with the order changes
// it made (Rex 11-08: "GIs being indecisive ... like they're given multiple orders at the same time").
#define DOCTRINE_STEP(call) do { call; if (cfg.DebugOrders) OrderAudit::After(pHouse, #call); } while (0)

namespace
{
	// (houseIndex, ruleIndex) -> frame the rule may fire again.
	std::map<std::pair<int, int>, int> g_cooldownUntil;
	// (houseIndex, ruleIndex) -> frame the rule was last evaluated, so each
	// rule checks at its own Period even though the base tick is fast.
	std::map<std::pair<int, int>, int> g_lastRuleEval;
	// houseIndex -> last frame we ticked. The game re-runs HouseClass::Update
	// with a frozen frame counter while paused, which turned one tick into a
	// burst of identical ones.
	std::map<int, int> g_lastTickFrame;
	std::set<std::string> g_unknownObsWarned;
	// Houses already logged in the human/AI census (once each per game).
	std::set<int> g_censusLogged;

	bool Compare(double const value, const std::string& op, double const threshold)
	{
		if (op == ">")  return value > threshold;
		if (op == ">=") return value >= threshold;
		if (op == "<")  return value < threshold;
		if (op == "<=") return value <= threshold;
		if (op == "=")  return value == threshold;
		return false;
	}
}

void Engine::TickHouse(HouseClass* pHouse)
{
	if (!DoctrineConfig::Instance.Parsed)
		DoctrineConfig::EnsureParsed();
	// Every house's own set of tags (its country, side and difficulty overrides), before anything reads them.
	DoctrineConfig::PrepareHouses();
	// Remap AITriggerType difficulty flags once, now that they're loaded.
	AITriggerDifficulty::EnsureApplied();
	// AITrigger gate: hold triggers off for AITriggerDelay frames so DoctrineExt
	// gets a head start (no-op when the delay is 0).
	AITriggerDifficulty::GateTick(Unsorted::CurrentFrame);
	// Per-unit passes over every AI's units (once per frame however many houses tick; each reads the unit's
	// owner's set).
	Deploy::Sweep();
	GarrisonFire::Sweep();

	if (!pHouse)
		return;

	// From here on every tag reads as this house's set sees it ("<Tag>.Ants=", "<Tag>.Hard=" etc.).
	DoctrineConfig::HouseScope const scope(pHouse);
	auto const& cfg = DoctrineConfig::Get();
	if (cfg.Rules.empty())
		return;

	// One-time census of every house's human/AI status, so we can prove which
	// houses DoctrineExt will act on vs skip — the human player must never be
	// acted upon. IsControlledByHuman()/IsHumanPlayer are the sync-safe checks;
	// IsCurrentPlayer() is per-machine (logged for context only, never used for
	// logic — it would desync).
	if (cfg.DebugTicks && g_censusLogged.insert(pHouse->ArrayIndex).second)
		Debug::Log("[DoctrineExt] census house=%s#%d human=%d isHumanPlayer=%d "
			"isCurrentPlayer=%d defeated=%d observer=%d neutral=%d\n",
			pHouse->get_ID(), pHouse->ArrayIndex,
			pHouse->IsControlledByHuman(), pHouse->IsHumanPlayer,
			pHouse->IsCurrentPlayer(), pHouse->Defeated,
			pHouse->IsObserver(), pHouse->IsNeutral());

	if (pHouse->Defeated || pHouse->IsControlledByHuman()
		|| pHouse->IsObserver() || pHouse->IsNeutral())
		return;

	// Base tick: fast and cheap (steering + due-checks), staggered per house,
	// deterministically (sync-safe — a pure function of synced state).
	int const sense = cfg.SenseInterval > 0 ? cfg.SenseInterval : 15;
	int const defPeriod = cfg.RulePeriod > 0 ? cfg.RulePeriod : 150;
	int const frame = Unsorted::CurrentFrame;
	if ((frame + pHouse->ArrayIndex * 7) % sense != 0)
		return;

	auto const lastIt = g_lastTickFrame.find(pHouse->ArrayIndex);
	if (lastIt != g_lastTickFrame.end() && lastIt->second == frame)
		return;
	g_lastTickFrame[pHouse->ArrayIndex] = frame;
	// DebugOrders: what changed since the last tick, the engine did (OrderAudit).
	if (cfg.DebugOrders) OrderAudit::Begin(pHouse);

	// Learn the map's movement lanes (self-throttled). Cheap and pointer-safe.
	LaneTracker::Sample(frame);
	// Fade the death-zone heatmap (self-throttled; deaths feed it via the hook).
	DeathZones::Decay(frame);

	// Steering pass (every base tick, so pursuit tracks the raid closely): keep
	// live intercept teams pointed at the current nearest raider. Skipped for
	// houses without an active intercept so the raider scan isn't paid for.
	if (Teams::HasActiveIntercept(pHouse))
	{
		double v = 0.0;
		TechnoClass* pRaider = nullptr;
		Observations::Get(pHouse, "EnemyAirIncoming", v, &pRaider);
		DOCTRINE_STEP(Teams::SteerIntercepts(pHouse, pRaider));
	}

	// Hold the base perimeter (learned outer edge), not the centre.
	if (Teams::HasActiveDefend(pHouse))
		DOCTRINE_STEP(Teams::SteerDefenders(pHouse));

	// Hunt teams approach the current top ace from its weak side (6c).
	if (Teams::HasActiveHunt(pHouse))
	{
		double v = 0.0;
		TechnoClass* pAce = nullptr;
		Observations::Get(pHouse, "EnemyUnitKills", v, &pAce);
		DOCTRINE_STEP(Teams::SteerHunters(pHouse, pAce));
	}

	// Decapitate teams press the enemy's current priority structure (§10h).
	if (Teams::HasActiveDecap(pHouse))
		DOCTRINE_STEP(Teams::SteerDecap(pHouse));

	// Base-flood relief (§10d C): unclog a hoarding base by sending idle armed
	// units to Hunt. Self-throttled + opt-in (FloodThreshold=0 disables).
	DOCTRINE_STEP(Teams::FloodResponse(pHouse));

	// Reserve spender (§10f): spend surplus cash on the modder's build list
	// instead of hoarding. Self-throttled + opt-in (ReserveAmount=0 disables).
	DOCTRINE_STEP(Teams::ReserveSpend(pHouse));

	// Garrison doctrine (§10e): fill vacant occupiable buildings with Occupier
	// infantry via the correct enter flags. Self-throttled + opt-in.
	DOCTRINE_STEP(Teams::GarrisonDoctrine(pHouse));

	// Crate doctrine (§10i): a persistent, dedicated squad that stands by (spread
	// out) and races for crates, sized from [CrateRules]; or the older single-
	// grabber path. Both self-throttled + opt-in; the squad supersedes the single
	// grabber when enabled so they don't fight over the same units.
	if (DoctrineConfig::Get().CrateSquad)
	{
		DOCTRINE_STEP(Teams::CrateSquadDoctrine(pHouse));   // detect + recruit (throttled)
		DOCTRINE_STEP(Teams::SteerCrateSquad(pHouse));      // keep chasers moving (every tick)
		DOCTRINE_STEP(Teams::CrateWaterSquad(pHouse));      // water crates via naval/amphibious units
		DOCTRINE_STEP(Teams::SteerCrateWaterSquad(pHouse));
	}
	else
	{
		DOCTRINE_STEP(Teams::CrateDoctrine(pHouse));
		// Steer the crate-grab team onto the crate each tick (sticks vs the AI).
		if (Teams::HasActiveCrate(pHouse))
			DOCTRINE_STEP(Teams::SteerCrate(pHouse));
	}

	// Economy opening (§10k): secure income FIRST with the starting cash — barracks +
	// derrick capture if one is near, else force a refinery — holding offensive
	// production until income is up. Runs before capture so the barracks is planned
	// first. Self-throttled + opt-in; releases once the house owns an income building.
	DOCTRINE_STEP(Teams::EconomyOpening(pHouse));
	// (The broke-window firesale is blocked at its source by the BuildingClass::Sell hook
	// 0x44717D -> Teams::ShouldBlockSell, not here — no per-tick pass needed.)

	// Counter-engineer / urgent response (§10l): retask units onto enemy engineers coming for
	// our buildings, deny-sell what can't be saved. Every tick, and FIRST, so urgent defense
	// claims units before capture and rush squads do. Opt-in.
	DOCTRINE_STEP(Teams::CounterEngineers(pHouse));
	// Engineer pickets: units posted on the bearings engineers come from (after the counter-engineer,
	// so a picket it has just retasked is left to it). Pass throttled; steering every tick. Opt-in.
	DOCTRINE_STEP(Teams::EngineerPickets(pHouse));
	DOCTRINE_STEP(Teams::SteerPickets(pHouse));
	// Walls: wall in what engineers go for, early, through the AI's own base plan. Pass throttled. Opt-in.
	DOCTRINE_STEP(Teams::WallDoctrine(pHouse));

	// Capture doctrine (§10j): grab neutral/enemy tech buildings (oil derricks etc.)
	// with engineers, nearest-first. Additive production only — can't destabilise the
	// base. Pass throttled; steering every tick so the capture order sticks. Opt-in.
	DOCTRINE_STEP(Teams::CaptureDoctrine(pHouse));
	DOCTRINE_STEP(Teams::SteerCapture(pHouse));

	// Engineer rush (§10m): escorted engineers at enemy buildings near base whose door the
	// enemy can't cover. Pass throttled; steering every tick. Opt-in.
	DOCTRINE_STEP(Teams::EngineerRush(pHouse));
	DOCTRINE_STEP(Teams::SteerEngineerRush(pHouse));

	// Commander takeover: if the base AI sits idle (its own aimd/AITrigger teams
	// never attack) for CommanderIdleTime, DoctrineExt seizes command and drives
	// the idle army into an assault. Evaluation throttled; steering every tick so
	// the assault sticks against the base AI. Opt-in (IdleTime=0 disables).
	DOCTRINE_STEP(Teams::CommanderTakeover(pHouse));
	DOCTRINE_STEP(Teams::SteerCommander(pHouse));

	// Air-defense (AA P1): keep AA firepower scaled to the enemy's air strength,
	// building more AntiAir as the enemy adds aircraft, and screen AA forward split
	// across incoming-air bearings. Self-throttled + opt-in. Steering every tick.
	DOCTRINE_STEP(Teams::AirDefense(pHouse));
	DOCTRINE_STEP(Teams::SteerAirDefense(pHouse));

	// Naval doctrine: force a Naval Yard + navy when there's water and the prereqs
	// are met (the base AI rarely does). Self-throttled + opt-in.
	DOCTRINE_STEP(Teams::NavalDoctrine(pHouse));

	// Greedy base-expansion/economy: scale production to land and economy to reachable
	// wealth (reads WarZoneExt Wealth when present). Self-throttled + opt-in.
	DOCTRINE_STEP(Teams::BaseExpansion(pHouse));

	// Force-comparison rush (§10g): all-in when we dominate the weakest enemy;
	// allied AIs converge on the same target. Self-throttled + opt-in.
	DOCTRINE_STEP(Teams::RushCheck(pHouse));

	// Forced budget: a cash-strapped AI finishes its priority buildings (e.g. a
	// FreeUnit-inflated refinery) instead of selling its base to afford them.
	// Self-throttled + opt-in ([Doctrine.Budget] PriorityBuildings=...).
	DOCTRINE_STEP(Teams::ForcedBudget(pHouse));

	// Team-fill trace (~every 5s under DebugTicks): shows produced units
	// joining live doctrine teams via engine-side recruiting over time.
	if (cfg.DebugTicks && (frame % (sense * 5)) < sense)
		Teams::LogTeamFill(pHouse);

	// Lane-heatmap trace (~every 10s under DebugTicks): shows the learned
	// hottest enemy-approach bearing/strength near this house's base.
	if (cfg.DebugTicks && (frame % (sense * 10)) < sense)
	{
		double a = 0.0; int s = 0;
		if (LaneTracker::HottestLaneBearing(pHouse, a, s))
			Debug::Log("[DoctrineExt] lane house=%s#%d hottest bearing=%.2frad strength=%d\n",
				pHouse->get_ID(), pHouse->ArrayIndex, a, s);
		double da = 0.0; int ds = 0;
		if (DeathZones::HottestBearing(pHouse, da, ds))
			Debug::Log("[DoctrineExt] deathzone house=%s#%d hottest bearing=%.2frad strength=%d\n",
				pHouse->get_ID(), pHouse->ArrayIndex, da, ds);
		// Prereq/TechLevel audit of this AI house's owned units (once per type).
		Teams::PrereqAudit(pHouse);
	}

	// Evaluate high-priority rules first so an urgent aggressive rule claims
	// (and can preempt for) a team slot before passive rules fill them. Stable
	// order within equal priority keeps behaviour predictable.
	std::vector<size_t> order(cfg.Rules.size());
	for (size_t i = 0; i < order.size(); ++i) order[i] = i;
	std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) {
		return cfg.Rules[a].Priority > cfg.Rules[b].Priority;
	});

	for (size_t oi = 0; oi < order.size(); ++oi)
	{
		size_t const ri = order[oi];
		auto const& rule = cfg.Rules[ri];
		if (rule.WhenObs.empty())
			continue; // inert (unparseable When=, warned at parse time)

		auto const key = std::make_pair(pHouse->ArrayIndex, static_cast<int>(ri));

		// Per-rule evaluation cadence: a rule only checks every its Period
		// (default RulePeriod), so fast air polls often while expensive rules
		// stay slow even though the base tick is frequent.
		int const rulePeriod = rule.Period > 0 ? rule.Period : defPeriod;
		auto const evIt = g_lastRuleEval.find(key);
		if (evIt != g_lastRuleEval.end() && frame - evIt->second < rulePeriod)
			continue;
		g_lastRuleEval[key] = frame;

		auto const it = g_cooldownUntil.find(key);
		if (it != g_cooldownUntil.end() && frame < it->second)
			continue;

		double value = 0.0;
		TechnoClass* pTarget = nullptr;
		if (!Observations::Get(pHouse, rule.WhenObs, value, &pTarget))
		{
			if (g_unknownObsWarned.insert(rule.WhenObs).second)
				Debug::Log("[DoctrineExt] WARNING: rule %s uses unknown observation "
					"%s, rule is inert.\n", rule.Name.c_str(), rule.WhenObs.c_str());
			continue;
		}

		if (cfg.DebugTicks)
			Debug::Log("[DoctrineExt] tick house=%s#%d rule=%s %s=%.1f (want %s%.1f)\n",
				pHouse->get_ID(), pHouse->ArrayIndex, rule.Name.c_str(),
				rule.WhenObs.c_str(), value, rule.WhenOp.c_str(), rule.WhenValue);

		if (!Compare(value, rule.WhenOp, rule.WhenValue))
			continue;

		if (Teams::Dispatch(pHouse, rule, value, pTarget))
		{
			// Cooldown=0 still waits one period, or a satisfied condition
			// would re-dispatch every tick until the threat clears.
			int const wait = rule.Cooldown > 0 ? rule.Cooldown : rulePeriod;
			g_cooldownUntil[key] = frame + wait;
		}
		else
		{
			// A failed dispatch (no slot, nothing buildable) retries after
			// one period instead of spamming every tick.
			g_cooldownUntil[key] = frame + rulePeriod;
		}
	}
	if (cfg.DebugOrders) OrderAudit::After(pHouse, "Dispatch(rules)");
}

void Engine::Reset()
{
	g_cooldownUntil.clear();
	g_lastRuleEval.clear();
	g_lastTickFrame.clear();
	g_unknownObsWarned.clear();
	g_censusLogged.clear();
}

// HouseClass::Update, at the same entry point Ares/Antares hook for their
// per-house per-frame work (same-address hooks chain legally). ECX = this.
DEFINE_HOOK(0x4F8440, DoctrineExt_HouseClass_Update_SenseTick, 0x5)
{
	GET(HouseClass* const, pThis, ECX);
	Engine::TickHouse(pThis);
	return 0;
}

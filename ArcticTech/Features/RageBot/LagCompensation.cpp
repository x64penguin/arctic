#include "LagCompensation.h"
#include "AnimationSystem.h"
#include "../Misc/Prediction.h"
#include "../../SDK/Interfaces.h"
#include "../../SDK/Globals.h"
#include "../AntiAim/AntiAim.h"
#include "../../Utils/Utils.h"
#include <algorithm>
#include "../../SDK/NetMessages.h"
#include "../Visuals/ESP.h"
#include "Exploits.h"

#include <cmath>

LagRecord* CLagCompensation::BackupData(CBasePlayer* player) {
	LagRecord* record = new LagRecord;

	record->player = player;
	record->m_vecAbsOrigin = player->GetAbsOrigin();
	RecordDataIntoTrack(player, record);

	return record;
}

void CLagCompensation::RecordDataIntoTrack(CBasePlayer* player, LagRecord* record) {
	record->player = player;

	record->m_angEyeAngles = player->m_angEyeAngles();
	record->m_flSimulationTime = player->m_flSimulationTime();
	record->m_vecOrigin = player->m_vecOrigin();
	record->m_fFlags = player->m_fFlags();
	record->m_flCycle = player->m_flCycle();
	record->m_nSequence = player->m_nSequence();
	record->m_flDuckAmout = player->m_flDuckAmount();
	record->m_flDuckSpeed = player->m_flDuckSpeed();
	record->m_vecMaxs = player->m_vecMaxs();
	record->m_vecMins = player->m_vecMins();
	record->m_vecVelocity = player->m_vecVelocity();
	record->m_vecAbsAngles = player->GetAbsAngles();

	if (!record->bone_matrix_filled) {
		memcpy(record->bone_matrix, player->GetCachedBoneData().Base(), sizeof(matrix3x4_t) * player->GetCachedBoneData().Count());
		record->bone_matrix_filled = true;
	}

	memcpy(record->animlayers, player->GetAnimlayers(), sizeof(AnimationLayer) * 13);
}

void CLagCompensation::BacktrackEntity(LagRecord* record, bool copy_matrix, bool use_aim_matrix) {
	CBasePlayer* player = record->player;

	//player->m_flSimulationTime() = record->m_flSimulationTime;
	player->m_vecOrigin() = record->m_vecOrigin;
	player->SetAbsOrigin(record->m_vecAbsOrigin);
	player->m_fFlags() = record->m_fFlags;
	player->m_flCycle() = record->m_flCycle;
	player->m_nSequence() = record->m_nSequence;
	player->m_flDuckAmount() = record->m_flDuckAmout;
	player->m_flDuckSpeed() = record->m_flDuckSpeed;
	player->m_vecVelocity() = record->m_vecVelocity;
	player->SetAbsAngles(record->m_vecAbsAngles);
	player->ForceBoneCache();

	player->SetCollisionBounds(record->m_vecMins, record->m_vecMaxs);

	if (copy_matrix) {
		if (use_aim_matrix) {
			memcpy(player->GetCachedBoneData().Base(), record->clamped_matrix, player->GetCachedBoneData().Count() * sizeof(matrix3x4_t));
		}
		else {
			memcpy(player->GetCachedBoneData().Base(), record->bone_matrix, player->GetCachedBoneData().Count() * sizeof(matrix3x4_t));
		}
	}
}

void LagRecord::BuildMatrix() {
	memcpy(clamped_matrix, aim_matrix, 128 * sizeof(matrix3x4_t));
	memcpy(safe_matrix, opposite_matrix, 128 * sizeof(matrix3x4_t));

	if (config.antiaim.angles.legacy_desync->get())
		return;

	auto backup_eye_angle = player->m_angEyeAngles();

	player->ClampBonesInBBox(safe_matrix, BONE_USED_BY_HITBOX);

	if (config.ragebot.aimbot.roll_resolver->get())
		player->m_angEyeAngles().roll = config.ragebot.aimbot.roll_angle->get() * (resolver_data.side != 0 ? resolver_data.side : 1);
	
	player->ClampBonesInBBox(clamped_matrix, BONE_USED_BY_ANYTHING);

	player->m_angEyeAngles() = backup_eye_angle;
}

void CLagCompensation::OnNetUpdate() {
	if (!Cheat.InGame)
		return;

	INetChannel* nc = ClientState->m_NetChannel;
	auto nci = EngineClient->GetNetChannelInfo();

	for (int i = 0; i < ClientState->m_nMaxClients; i++) {
		CBasePlayer* pl = (CBasePlayer*)EntityList->GetClientEntity(i);

		if (!pl || !pl->IsAlive() || pl == Cheat.LocalPlayer || pl->m_bDormant() || pl->m_iHealth() <= 0 || pl->m_lifeState() != LIFE_ALIVE)
			continue;

		auto& records = lag_records[i];

		if (!records.empty() && pl->m_flSimulationTime() == pl->m_flOldSimulationTime())
			continue;

		LagRecord* prev_record = !records.empty() ? &records.back() : nullptr;

		if (prev_record && prev_record->player != pl) {
			records.clear();
			prev_record = nullptr;
		}

		if (prev_record && prev_record->animlayers[ANIMATION_LAYER_ALIVELOOP].m_flCycle == pl->GetAnimlayers()[ANIMATION_LAYER_ALIVELOOP].m_flCycle) {
			pl->m_flOldSimulationTime() = pl->m_flSimulationTime();
			continue;
		}

		LagRecord* new_record = &records.emplace_back();

		new_record->prev_record = prev_record;
		new_record->update_tick = GlobalVars->tickcount;			
		new_record->m_flSimulationTime = pl->m_flSimulationTime();
		new_record->m_flServerTime = EngineClient->GetLastTimeStamp();

		new_record->shifting_tickbase = max_simulation_time[i] >= new_record->m_flSimulationTime;

		if (new_record->m_flSimulationTime > max_simulation_time[i] || abs(max_simulation_time[i] - new_record->m_flSimulationTime) > 3.f)
			max_simulation_time[i] = new_record->m_flSimulationTime;

		last_update_tick[i] = GlobalVars->tickcount;

		AnimationSystem->UpdateAnimations(pl, new_record, records);
		RecordDataIntoTrack(pl, new_record);

        LagRecord* prev_valid = nullptr;
        for (int j = records.size() - 2; j > 0; j--) {
            auto r = &records[j];
            if (r->shifting_tickbase)
                continue;
            prev_valid = r;
            break;
        }

		if (prev_valid)
			new_record->breaking_lag_comp = (prev_record->m_vecOrigin - new_record->m_vecOrigin).LengthSqr() > 4096.f;

		if (config.visuals.esp.shared_esp->get() && !EngineClient->IsVoiceRecording() && nc) {
			if (config.visuals.esp.share_with_enemies->get() || !pl->IsTeammate()) {
				SharedESP_t msg;

				player_info_t pinfo;
				EngineClient->GetPlayerInfo(i, &pinfo);

				msg.m_iPlayer = pinfo.userId;
				msg.m_ActiveWeapon = pl->GetActiveWeapon() ? pl->GetActiveWeapon()->m_iItemDefinitionIndex() : 0;
				msg.m_iHealth = pl->m_iHealth();
				msg.m_vecOrigin = new_record->m_vecOrigin;

				NetMessages->SendNetMessage((SharedVoiceData_t*)&msg);
			}
		}

		while (records.size() > (pl->IsTeammate() ? 4 : 64)) // super puper proper lagcomp
			records.pop_front();

		INetChannelInfo* nci = EngineClient->GetNetChannelInfo();
		if (config.visuals.esp.show_server_hitboxes->get() && nci && nci->IsLoopback())
			pl->DrawServerHitboxes(GlobalVars->interval_per_tick, true);
	}
}

__declspec(noinline) LagRecord* CLagCompensation::ExtrapolateRecord(LagRecord* record, int ticks) {
	if (!this) {
		return nullptr;
	}


	if (!record || !record->player || !GlobalVars) {
		return nullptr;
	}

	if (ticks <= 0) {
		return nullptr;
	}

	const float time = TICKS_TO_TIME(ticks);

	int playerIndex = record->player->EntIndex();
	if (playerIndex < 0 || playerIndex >= 64) {
		return nullptr;
	}

	auto& records = extrapolated_records[playerIndex];

	while (records.size() > 64) {
		records.pop_front();
	}

	records.emplace_back();
	LagRecord* new_record = &records.back();

	if (!new_record) {
		return nullptr;
	}

	*new_record = *record;
	new_record->m_flSimulationTime += time;
	new_record->update_tick += ticks;

	if (cvars.sv_gravity) {
		float gravity = cvars.sv_gravity->GetFloat();
		float interval = GlobalVars->interval_per_tick;

		for (int i = 0; i < ticks; i++) {
			Vector move = record->m_vecVelocity * interval;
			new_record->m_vecOrigin += move;

			if (!(record->m_fFlags & FL_ONGROUND)) {
				new_record->m_vecVelocity.z -= gravity * interval;
			}
		}
	}

	new_record->m_vecAbsOrigin = new_record->m_vecOrigin;

	Utils::MatrixMove(new_record->aim_matrix, 128, record->m_vecOrigin, new_record->m_vecOrigin);
	Utils::MatrixMove(new_record->opposite_matrix, 128, record->m_vecOrigin, new_record->m_vecOrigin);

	return new_record;
}

float CLagCompensation::GetLerpTime() {
	static const auto cl_interp = CVar->FindVar("cl_interp");
	static const auto cl_updaterate = CVar->FindVar("cl_updaterate");
	static const auto sv_minupdaterate = CVar->FindVar("sv_minupdaterate");
	static const auto sv_maxupdaterate = CVar->FindVar("sv_maxupdaterate");
	static const auto cl_interp_ratio = CVar->FindVar("cl_interp_ratio");
	static const auto sv_min_interp_ratio = CVar->FindVar("sv_client_min_interp_ratio");
	static const auto sv_max_interp_ratio = CVar->FindVar("sv_client_max_interp_ratio");

	const float update_rate = std::clamp<float>(cl_updaterate->GetFloat(), sv_minupdaterate->GetFloat(), sv_maxupdaterate->GetFloat());
	const float interp_ratio = std::clamp<float>(cl_interp_ratio->GetFloat(), sv_min_interp_ratio->GetFloat(), sv_max_interp_ratio->GetFloat());

	return std::clamp<float>(interp_ratio / update_rate, cl_interp->GetFloat(), 1.f);
}

bool CLagCompensation::ValidRecord(LagRecord* record) {
	if (!record || !record->player || record->shifting_tickbase || record->breaking_lag_comp || record->invalid)
		return false;

	bool is_active_exploits = Exploits->GetExploitType() != 0;
	bool in_charge = Exploits->InRecharge();

	if (is_active_exploits && in_charge)
		return false;

	INetChannelInfo* nci = EngineClient->GetNetChannelInfo();

	if (!nci)
		return false;

	float latency = nci->GetLatency(FLOW_OUTGOING) + nci->GetLatency(FLOW_INCOMING);

	int sv_max_usercmd_future_ticks = 8;
	float possible_future_tick = Exploits->GetServerTick() + TIME_TO_TICKS(latency) + sv_max_usercmd_future_ticks;

	float correct = 0;
	correct += latency;
	correct += GetLerpTime();
	correct = std::clamp(correct, 0.0f, cvars.sv_maxunlag->GetFloat());

	float simtime = record->m_flSimulationTime;
	float delta_time = correct - (GlobalVars->curtime - record->m_flSimulationTime);
	float delta_time_unshifted = correct - (GlobalVars->curtime - GlobalVars->interval_per_tick - simtime);
	float delta_time_shifted = correct - (GlobalVars->curtime + GlobalVars->interval_per_tick - simtime);

	int ping_additive = config.misc.miscellaneous.ping_spike->get() ? config.misc.miscellaneous.ping_spike_amount->get() / 1000.f : 0;

	float current_max_unlag = (is_active_exploits && !in_charge) ? std::abs(cvars.sv_maxunlag->GetFloat()) + ping_additive : std::abs(cvars.sv_maxunlag->GetFloat());

	if (std::fabsf(delta_time) >= current_max_unlag || TIME_TO_TICKS(simtime + GetLerpTime()) > possible_future_tick) {
		return false;
	}

	int extra_choke = ctx.fake_duck ? 14 - ClientState->GetChokedCommands() : 0;
	int server_tickcount = GlobalVars->tickcount + latency + extra_choke;

	float deadtime = std::floor((server_tickcount * GlobalVars->interval_per_tick - current_max_unlag) / GlobalVars->interval_per_tick + .5);

	if (is_active_exploits && !in_charge) {
		if (!Exploits->GetExploitType() == 2) {
			return (std::fabsf(delta_time_unshifted) < current_max_unlag && std::fabsf(delta_time_shifted) < current_max_unlag);
		}

		int cmdnum = ClientState->m_nLastOutgoingCommand + ClientState->m_nChokedCommands;
		auto tb_info = Exploits->GetTickbaseInfo(cmdnum);

		bool defensive_ended = !Exploits->InDefensive() && (Exploits->GetDefensiveTicks() <= 5 && Exploits->GetDefensiveTicks() >= 0);
		bool is_lagcomp_broken = !defensive_ended || tb_info->tickbase_diff < ctx.corrected_tickbase;

		return (std::fabsf(delta_time_unshifted) < current_max_unlag && std::fabsf(delta_time_shifted) < current_max_unlag) && is_lagcomp_broken;
	}
}

LagRecord* CLagCompensation::GetLastRecord(int idx) {
	LagRecord* record = nullptr;
	auto& records = lag_records[idx];
	for (auto it = records.rbegin(); it != records.rend(); it++) {
		if (!ValidRecord(&*it)) {
			if (it->breaking_lag_comp || it->invalid)
				break;

			continue;
		}
		record = &*it;
	}

	return record;
}

void CLagCompensation::Reset(int index) {
	if (index != -1) {
		lag_records[index].clear();
		max_simulation_time[index] = 0.f;
		last_update_tick[index] = 0;
	}
	else {
		for (int i = 0; i < lag_records.size(); i++) {
			lag_records[i].clear();
			max_simulation_time[i] = 0.f;
			last_update_tick[i] = 0;
		}
	}
}

void CLagCompensation::Invalidate(int index) {
	for (auto& record : lag_records[index])
		record.invalid = true;
}

CLagCompensation* LagCompensation = new CLagCompensation;
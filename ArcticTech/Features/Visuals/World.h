#pragma once

class CViewSetup;

class CWorld {
	float m_flFOVOverriden = 0.f;

	struct SkyboxEntry {
		std::string displayName;
		std::string internalName;
	};

	std::vector<SkyboxEntry> g_Skyboxes;
	std::string NormalizeSkyboxName(const std::string& fileName);

public:
	void Modulation();
	void Fog();
	void RemoveBlood();
	void SkyBox();
	void DumpSkyboxes();
	std::vector<std::string> GetSkyboxes();
	void ProcessCamera(CViewSetup* view_setup);
	void OverrideSensitivity();
	void Smoke();
	void Crosshair();
	void SunDirection();
};

extern CWorld* World;
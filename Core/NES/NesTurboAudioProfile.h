#pragma once
#include "pch.h"
#include <optional>

struct RomData;

enum class TurboAudioResult : uint32_t
{
	Registered,
	AlreadyRegistered,
	NeedsRecording,
	Unsupported,
	InvalidRom,
	Recording,
	InsufficientTrace,
	VerificationFailed,
	SaveFailed,
	NotRecording,
};

struct NesTurboAudioProfile
{
	uint16_t ProgramStart = 0x8000;
	uint16_t CallAddress = 0;
	uint16_t Entry = 0;
	string ProgramHash;
	bool Smb = false;
	vector<uint16_t> Inputs;
	vector<uint16_t> Queues;

	static std::optional<NesTurboAudioProfile> Find(RomData& rom);
	static TurboAudioResult Register(string filename);
	static bool CanRecord(const RomData& rom);
	static string FixedProgramHash(const RomData& rom);
	bool Save(const string& imageHash) const;
};

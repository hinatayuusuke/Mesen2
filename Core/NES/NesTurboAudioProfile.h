#pragma once
#include "pch.h"
#include "NES/NesTurboAudioStorage.h"
#include <optional>
#include <array>

struct RomData;

enum class TurboAudioResult : uint32_t
{
	Registered,
	AlreadyRegistered,
	InsufficientTrace,
	VerificationFailed,
	SaveFailed,
	Extended,
	LegacyCoverageRequired,
	VerificationDataUnavailable,
	VerificationHistoryFull,
};

enum class NesTurboAudioDriver : uint8_t
{
	Recorded,
	MachRider,
	DragonQuest4,
	Analyzed,
};

enum class NesAudioMapper : uint8_t
{
	Linear = '0', Mmc1 = '1', Mmc3 = '4', Vrc2c = 'V'
};

struct NesTurboAudioProfile
{
	using PrgBanks = std::array<uint32_t, 4>;
	using Routine = std::pair<uint16_t, uint32_t>;
	struct InlineBlock
	{
		Routine Start;
		Routine End;
	};
	static constexpr size_t MaxBankConfigurations = 64;
	static constexpr size_t MaxCommands = 96;
	static constexpr size_t MaxInputs = 256;
	static constexpr size_t MaxDirectWrites = 256;
	static constexpr size_t MaxEvidenceFiles = 128;

	uint16_t ProgramStart = 0x8000;
	uint16_t CallAddress = 0;
	uint16_t Entry = 0;
	string ProgramHash;
	bool Smb = false;
	vector<uint16_t> Inputs;
	vector<uint16_t> Queues;
	uint32_t EntryOffset = 0;
	vector<PrgBanks> Banks;
	NesTurboAudioDriver Driver = NesTurboAudioDriver::Recorded;
	vector<Routine> Commands = {};
	vector<Routine> DirectWrites = {};
	vector<uint16_t> SharedRam = {};
	uint32_t VerifiedFrames = 0;
	uint32_t VerifiedSegments = 0;
	std::optional<InlineBlock> OutputBlock = {};
	std::optional<uint32_t> DmcPrgBank = {};
	vector<string> Evidence = {};
	bool ProtectLegacy = false;
	bool EvidenceInvalid = false;
	string FileHash = {};
	NesAudioMapper Mapper = NesAudioMapper::Linear;

	bool Uses8kBanks() const { return Mapper == NesAudioMapper::Mmc3 || Mapper == NesAudioMapper::Vrc2c; }

	uint32_t PrgBankSize() const { return Uses8kBanks() ? 0x2000 : 0x4000; }
	size_t PrgBankCount() const { return Uses8kBanks() ? 4 : 2; }

	bool Banked() const { return Mapper != NesAudioMapper::Linear || !Banks.empty() || Driver == NesTurboAudioDriver::DragonQuest4; }
	// Unlike MMC1, VRC2c can replay the first sample even if the intro had
	// no DMC writes. Keep DmcPrgBank as a record of actual sample verification.
	bool HasDmcWindow() const { return DmcPrgBank || (Mapper == NesAudioMapper::Vrc2c && !Banks.empty()); }
	uint32_t DmcWindowStart() const { return DmcPrgBank ? *DmcPrgBank : Banks.front()[2]; }
	bool ReplaysCommands() const { return Driver != NesTurboAudioDriver::Recorded; }
	bool Analyzed() const { return Driver == NesTurboAudioDriver::Analyzed; }

	static std::optional<NesTurboAudioProfile> Find(RomData& rom);
	static bool CanRecord(const RomData& rom);
	static string ProgramImageHash(RomData& rom);
	bool Save(const string& imageHash, const NesTurboAudioSaveOptions& options = {});
};

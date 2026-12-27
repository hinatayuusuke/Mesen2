#pragma once
#ifdef LIBRETRO
#include <set>
#include "Shared/CdReader.h"

// A key identifies a live call (timer flag, physical bank, logical PC).
// The code behind the same call may change many times during a CD game.
class PceCdAudioProfiles
{
public:
	static constexpr uint32_t Xanadu = 0x87C140, Oedo = 0x85859E;
	static constexpr uint32_t CosmicFrame = 0x87C093, CosmicTimer = 0x87C113, CosmicMixer = 0x87C938;
	struct Driver
	{
		uint32_t Key = 0, Worker = 0;
		// One byte per logical slot. Zero denotes an unused slot,
		// otherwise the value is the physical bank plus one.
		uint64_t Mapping = 0;
		std::set<uint32_t> Blocks;
		string Digest;

		void Bind(uint16_t pc, uint8_t bank);
		bool Mapped(const uint8_t* mpr) const;
		void Trace(uint8_t bank, uint16_t address);
		bool MutableOperand(uint8_t bank, uint16_t address) const;
		bool Covers(uint8_t bank, uint16_t address) const;
		string Fingerprint(uint8_t* const* banks) const;
	};
	static string DiscId(DiscInfo& disc);
	explicit PceCdAudioProfiles(const string& discId);
	const Driver* Find(uint32_t key, uint32_t worker, const uint8_t* mpr, uint8_t* const* banks) const;
	void Add(const Driver& driver);
	bool Empty() const { return _drivers.empty(); }

private:
	static constexpr size_t MaxDrivers = 32, MaxBlocks = 384;
	string _id, _generation;
	vector<Driver> _drivers;
	bool _writable = false;
	bool Parse(const string& profile);
	string Encode() const;
};
#endif

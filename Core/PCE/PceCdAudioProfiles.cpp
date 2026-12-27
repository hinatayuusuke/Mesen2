#include "pch.h"
#ifdef LIBRETRO
#include "PCE/PceCdAudioProfiles.h"
#include "NES/NesTurboAudioStorage.h"
#include "Utilities/sha1.h"

namespace {
	constexpr char Format[] = "MesenPceCdTurboAudio1";
	constexpr uint32_t BlockSize = 16;
	uint32_t Block(uint8_t bank, uint16_t address)
	{
		return (uint32_t(bank) * 0x2000 + (address & 0x1FFF)) / BlockSize;
	}

	bool CodeBank(uint32_t bank)
	{
		return bank <= 0x87 || (bank >= 0xF8 && bank <= 0xFB);
	}
}

string PceCdAudioProfiles::DiscId(DiscInfo& disc)
{
	// Independent of paths, CUE text, subcode and file splitting. Sample
	// the IPL and distributed payload sectors without caching a whole CD.
	SHA1 hash;
	hash.update("MesenPceDisc1\n");
	bool data = false;
	for(auto& track : disc.Tracks) {
		bool audio = track.Format == TrackFormat::Audio;
		hash.update(std::to_string(track.FirstSector) + " " + std::to_string(track.SectorCount) + (audio ? " A\n" : " D\n"));
		if(audio) continue;
		if(!track.SectorCount || track.FileIndex >= disc.Files.size()) return {};
		std::set<uint32_t> sectors;
		for(unsigned i = 0; i < 16 && i < track.SectorCount; ++i) sectors.insert(i);
		for(unsigned i = 1; i <= 8; ++i) sectors.insert(uint64_t(track.SectorCount - 1) * i / 8);
		for(auto sector : sectors) {
			uint64_t pos = track.FileOffset + uint64_t(sector) * track.GetSectorSize();
			if(track.Format == TrackFormat::Mode1_2352) pos += 16;
			string payload;
			if(pos > INT32_MAX - 2048 || !disc.Files[track.FileIndex].ReadChunk(payload, int(pos), 2048)) return {};
			hash.update(payload);
		}
		data = true;
	}
	return data ? hash.final() : string();
}

void PceCdAudioProfiles::Driver::Bind(uint16_t pc, uint8_t bank)
{
	unsigned shift = (pc >> 13) * 8;
	if(!uint8_t(Mapping >> shift)) Mapping |= uint64_t(bank + 1) << shift;
}

bool PceCdAudioProfiles::Driver::Mapped(const uint8_t* mpr) const
{
	for(unsigned i = 0; i < 8; ++i) {
		uint8_t expected = uint8_t(Mapping >> (i * 8));
		if(expected && expected - 1 != mpr[i]) return false;
	}
	return true;
}

void PceCdAudioProfiles::Driver::Trace(uint8_t bank, uint16_t address)
{
	// One extra block marks an oversized trace as non-persistable.
	if(Blocks.size() <= MaxBlocks) Blocks.insert(Block(bank, address));
}

// Both players patch score pointers. Xanadu II also patches the pan
// mask and two ADC operands. Keep all opcodes and surrounding bytes.
bool PceCdAudioProfiles::Driver::MutableOperand(uint8_t bank, uint16_t address) const
{
	if(Worker == Oedo) return bank == 0x85 && (address == 0x617 || address == 0x618);
	return Worker == Xanadu && bank == 0x87 &&
		(address == 0x141 || address == 0x142 || address == 0x61F || address == 0x710 || address == 0x721);
}

bool PceCdAudioProfiles::Driver::Covers(uint8_t bank, uint16_t address) const
{
	return Blocks.count(Block(bank, address)) != 0;
}

string PceCdAudioProfiles::Driver::Fingerprint(uint8_t* const* banks) const
{
	if(Blocks.empty() || Blocks.size() > MaxBlocks || !Covers(uint8_t(Key >> 16), uint16_t(Key))) return {};
	string code;
	code.reserve(Blocks.size() * BlockSize);
	for(uint32_t block : Blocks) {
		uint32_t bank = block / (0x2000 / BlockSize);
		if(!CodeBank(bank) || !banks[bank]) return {};
		uint16_t offset = block * BlockSize & 0x1FFF;
		code.append(reinterpret_cast<const char*>(banks[bank] + offset), BlockSize);
		if((Worker == Xanadu && bank == 0x87) || (Worker == Oedo && bank == 0x85)) {
			for(unsigned i = 0; i < BlockSize; ++i) {
				if(MutableOperand(bank, offset + i)) code[code.size() - BlockSize + i] = 0;
			}
		}
	}
	SHA1 hash;
	hash.update(code);
	return hash.final();
}

PceCdAudioProfiles::PceCdAudioProfiles(const string& discId) : _id(discId)
{
	if(_id.empty()) return;
	NesTurboAudioStorage storage(_id);
	if(!storage.IsValid()) return;
	_generation = storage.Generation();
	_writable = _generation.empty() || Parse(storage.Profile());
	if(!_writable) _drivers.clear();
}

string PceCdAudioProfiles::Encode() const
{
	std::ostringstream out;
	out << Format << '\n' << _id << '\n' << _drivers.size() << '\n';
	for(auto& d : _drivers) {
		out << d.Key << ' ' << d.Worker << ' ' << d.Mapping << ' ' << d.Digest << ' ' << d.Blocks.size();
		for(auto block : d.Blocks) out << ' ' << block;
		out << '\n';
	}
	return out.str();
}

bool PceCdAudioProfiles::Parse(const string& profile)
{
	std::istringstream in(profile);
	string tag, id;
	size_t count;
	if(!(in >> tag >> id >> count) || tag != Format || id != _id || !count || count > MaxDrivers) return false;
	for(size_t i = 0; i < count; ++i) {
		Driver d;
		size_t blocks;
		if(!(in >> d.Key >> d.Worker >> d.Mapping >> d.Digest >> blocks) || !d.Key || d.Key >= (2u << 24) ||
			!CodeBank(uint8_t(d.Key >> 16)) || !blocks || blocks > MaxBlocks ||
			d.Digest.size() != 40 || d.Digest.find_first_not_of("0123456789ABCDEF") != string::npos) return false;
		if(uint8_t(d.Mapping >> ((uint16_t(d.Key) >> 13) * 8)) != uint8_t(d.Key >> 16) + 1 ||
			(d.Worker && !(d.Key == 0x7382DE && d.Worker == 0x68486D) &&
			 !(d.Key == CosmicFrame && d.Worker == CosmicTimer) &&
			 !(d.Key == 0x726003 && d.Worker == 0x72600C) &&
			 !(d.Key == 0x100E6CC && (d.Worker == Xanadu || d.Worker == Oedo)))) return false;
		for(size_t j = 0; j < blocks; ++j) {
			uint32_t block;
			if(!(in >> block) || !CodeBank(block / (0x2000 / BlockSize))) return false;
			d.Blocks.insert(block);
		}
		if(!d.Covers(uint8_t(d.Key >> 16), uint16_t(d.Key))) return false;
		_drivers.push_back(std::move(d));
	}
	return Encode() == profile;
}

const PceCdAudioProfiles::Driver* PceCdAudioProfiles::Find(uint32_t key, uint32_t worker, const uint8_t* mpr, uint8_t* const* banks) const
{
	for(auto& d : _drivers) {
		if(d.Key == key && d.Worker == worker && d.Mapped(mpr) && d.Fingerprint(banks) == d.Digest) return &d;
	}
	return nullptr;
}

void PceCdAudioProfiles::Add(const Driver& driver)
{
	if(!_writable || driver.Digest.empty() || _drivers.size() >= MaxDrivers) return;
	for(auto& d : _drivers) {
		if(d.Key == driver.Key && d.Worker == driver.Worker && d.Mapping == driver.Mapping &&
			d.Blocks == driver.Blocks && d.Digest == driver.Digest) return;
	}
	_drivers.push_back(driver);
	NesTurboAudioSaveOptions options;
	options.ExpectedHash = &_generation;
	string next = NesTurboAudioStorage(_id).Save(Encode(), {}, options);
	if(next.empty()) {
		_writable = false;
		MessageManager::Log("[PCE Turbo] CD profile not saved. Check save directory or reload after a concurrent change.");
	} else {
		_generation = next;
	}
}
#endif

#include "pch.h"
#include "NES/NesTurboAudioProfile.h"
#include "NES/RomData.h"
#include "NES/NesTurboAudio.h"
#include "Utilities/sha1.h"

namespace
{
	bool IsVrc4(const RomData& rom)
	{
		const auto& info = rom.Info;
		return (info.MapperID == 21 || info.MapperID == 23 || info.MapperID == 25) &&
			(info.SubMapperID == 1 || info.SubMapperID == 2);
	}

	constexpr char SmbPrgHash[] = "FEFA1097449A3A11EBF8C6199E905996C5DC8FBD";
	constexpr char SmbFdsPrgHash[] = "3634EB60AD0FBC60A07683CDF98CC6A1701B56A0";

	std::optional<NesTurboAudioProfile> Builtin(const RomData& rom, const string& imageHash)
	{
		if(rom.Info.Format == RomFormat::iNes && imageHash == "EA343F4E445A9050D4B4FBAC2C77D0693B1D0922") {
			return NesTurboAudioProfile{ 0x8000, 0x80E4, 0xF2D0, SmbPrgHash, true, {}, {}, 0, {} };
		}
		if(rom.Info.Format == RomFormat::Fds && imageHash == "383AD8E3890A95DE9595F0A6087648F51177DA13") {
			return NesTurboAudioProfile{ 0x6000, 0x60EA, 0xD2D0, SmbFdsPrgHash, true, {}, {}, 0, {} };
		}
		if(rom.Info.Format == RomFormat::iNes && rom.Info.MapperID == 0 && imageHash == "169494288B0424902EC29503229A828A8071E414") {
			return NesTurboAudioProfile{ 0x8000, 0, 0xEBEC, "DC68972AC4D087FA5AA7C7180465F438BE02FFE3", false,
				{ 0x1D, 0x3F, 0x40, 0x43, 0x47, 0x4A, 0xC0, 0xC1 }, {}, 0, {}, NesTurboAudioDriver::MachRider };
		}
		if(rom.Info.Format == RomFormat::iNes && rom.Info.MapperID == 1 && imageHash == "EE0AFB257550ED358546889457F88967C5E420FA") {
			return NesTurboAudioProfile{ 0x8000, 0, 0xC019, "4F5C643E6B2C960C3A9E010CB76499AED8408A7A", false,
				{ 0x0501, 0x0507 }, {}, 0x7C019, {}, NesTurboAudioDriver::DragonQuest4 };
		}
		return {};
	}

	bool ReadAddresses(istream& in, vector<uint16_t>& addresses, bool banked)
	{
		size_t count;
		if(!(in >> count) || count > (banked ? 0x2700 : 0x700)) {
			return false;
		}
		uint32_t address;
		for(size_t i = 0; i < count; i++) {
			if(!(in >> address) || (address >= 0x800 && (!banked || address < 0x6000 || address >= 0x8000)) ||
				(address >= 0x100 && address < 0x200) ||
				(!addresses.empty() && address <= addresses.back())) {
				return false;
			}
			addresses.push_back(static_cast<uint16_t>(address));
		}
		return true;
	}

	bool ReadBanks(istream& in, NesTurboAudioProfile& profile, size_t prgSize)
	{
		size_t count;
		if(!(in >> profile.EntryOffset >> count) || count == 0 || count > NesTurboAudioProfile::MaxBankConfigurations) {
			return false;
		}
		for(size_t i = 0; i < count; i++) {
			NesTurboAudioProfile::PrgBanks banks = {};
			for(size_t slot = 0; slot < profile.PrgBankCount(); slot++) {
				if(!(in >> banks[slot])) return false;
				if(profile.IsVrc6() && slot < 3 && banks[slot] == UINT32_MAX) continue;
				if(banks[slot] >= prgSize || banks[slot] % profile.PrgBankSize()) {
					return false;
				}
			}
			if(profile.IsVrc6()) {
				bool paired = banks[0] == UINT32_MAX ? banks[1] == UINT32_MAX :
					banks[0] % 0x4000 == 0 && banks[1] == banks[0] + 0x2000;
				if(!paired || banks[3] != prgSize - 0x2000) return false;
			}
			if((profile.Mapper == NesAudioMapper::Vrc2c && (banks[2] != prgSize - 0x4000 || banks[3] != prgSize - 0x2000)) ||
				((profile.Mapper == NesAudioMapper::Mmc3 || profile.Mapper == NesAudioMapper::Vrc4) && (banks[3] != prgSize - 0x2000 ||
				(banks[0] != prgSize - 0x4000 && banks[2] != prgSize - 0x4000))) ||
				(!profile.Analyzed() && banks[profile.Entry >= 0xC000] + (profile.Entry & 0x3FFF) != profile.EntryOffset) ||
				(!profile.Banks.empty() && banks <= profile.Banks.back())) {
				return false;
			}
			profile.Banks.push_back(banks);
		}
		return true;
	}

	bool ValidRoutine(uint32_t address, uint32_t offset, size_t prgSize, uint32_t bankSize)
	{
		return address >= 0x8000 && address <= 0xFFFF && offset < prgSize &&
			(bankSize ? offset % bankSize == address % bankSize : offset == (address - 0x8000) % prgSize);
	}

	bool ReadAnalyzed(istream& in, NesTurboAudioProfile& profile, size_t prgSize, bool banked)
	{
		if(banked ? !ReadBanks(in, profile, prgSize) : !(in >> profile.EntryOffset)) {
			return false;
		}
		size_t count;
		uint32_t bankSize = banked ? profile.PrgBankSize() : 0;
		if(!ValidRoutine(profile.Entry, profile.EntryOffset, prgSize, bankSize) ||
			!(in >> profile.VerifiedFrames >> profile.VerifiedSegments >> count) ||
			profile.VerifiedFrames == 0 || profile.VerifiedSegments == 0 || count > NesTurboAudioProfile::MaxCommands) {
			return false;
		}
		for(size_t i = 0; i < count; i++) {
			uint32_t address, offset;
			if(!(in >> address >> offset) || !ValidRoutine(address, offset, prgSize, bankSize)) {
				return false;
			}
			NesTurboAudioProfile::Routine command{ static_cast<uint16_t>(address), offset };
			if((!profile.Commands.empty() && profile.Commands.back() >= command) ||
				command == NesTurboAudioProfile::Routine{ profile.Entry, profile.EntryOffset }) {
				return false;
			}
			profile.Commands.push_back(command);
		}
		if(!(in >> count) || count > NesTurboAudioProfile::MaxDirectWrites) {
			return false;
		}
		for(size_t i = 0; i < count; i++) {
			uint32_t address, offset;
			if(!(in >> address >> offset) || offset >= prgSize ||
				address > 0xFFFF || !NesTurboAudio::IsSoundWrite(address, profile.IsVrc6())) {
				return false;
			}
			NesTurboAudioProfile::Routine writer{ static_cast<uint16_t>(address), offset };
			if(!profile.DirectWrites.empty() && profile.DirectWrites.back() >= writer) {
				return false;
			}
			profile.DirectWrites.push_back(writer);
		}
		return ReadAddresses(in, profile.SharedRam, banked) && profile.Inputs.size() <= NesTurboAudioProfile::MaxInputs &&
			profile.SharedRam.size() <= NesTurboAudioProfile::MaxInputs && profile.Queues.empty() &&
			std::none_of(profile.SharedRam.begin(), profile.SharedRam.end(), [&](uint16_t address) {
				return std::binary_search(profile.Inputs.begin(), profile.Inputs.end(), address);
			});
	}
	bool ReadOutputBlock(istream& in, NesTurboAudioProfile& profile, size_t prgSize, bool banked)
	{
		uint32_t start, startOffset, stop, stopOffset;
		uint32_t bankSize = banked ? profile.PrgBankSize() : 0;
		if(!(in >> start >> startOffset >> stop >> stopOffset) || start == stop ||
			(start == profile.Entry && startOffset == profile.EntryOffset) ||
			!ValidRoutine(start, startOffset, prgSize, bankSize) || !ValidRoutine(stop, stopOffset, prgSize, bankSize)) {
			return false;
		}
		profile.OutputBlock = { { static_cast<uint16_t>(start), startOffset }, { static_cast<uint16_t>(stop), stopOffset } };
		return !std::binary_search(profile.Commands.begin(), profile.Commands.end(), profile.OutputBlock->Start);
	}

	bool ReadEvidenceReferences(istream& in, NesTurboAudioProfile& profile)
	{
		in >> std::ws;
		if(in.eof()) {
			return true;
		}
		string tag;
		size_t count;
		unsigned protectLegacy;
		if(!(in >> tag >> protectLegacy >> count) || tag != "Evidence1" || protectLegacy > 1 ||
			count == 0 || count > NesTurboAudioProfile::MaxEvidenceFiles) {
			return false;
		}
		profile.ProtectLegacy = protectLegacy != 0;
		for(size_t i = 0; i < count; i++) {
			string hash;
			if(!(in >> hash) || hash.size() != 40 || hash.find_first_not_of("0123456789ABCDEF") != string::npos ||
				std::find(profile.Evidence.begin(), profile.Evidence.end(), hash) != profile.Evidence.end()) {
				return false;
			}
			profile.Evidence.push_back(std::move(hash));
		}
		return (in >> std::ws).eof();
	}
}

bool NesTurboAudioProfile::CanRecord(const RomData& rom)
{
	if(rom.Info.Format != RomFormat::iNes || rom.Info.HasEpsm) {
		return false;
	}
	size_t size = rom.PrgRom.size();
	if(rom.Info.MapperID == 1) {
		return size >= 0x4000 && size <= 0x80000 && size % 0x4000 == 0 &&
			std::max(0, rom.SaveRamSize) + std::max(0, rom.WorkRamSize) <= 0x2000;
	}
	bool vrc6 = rom.Info.MapperID == 26 && !rom.Info.SubMapperID;
	if(vrc6 || IsVrc4(rom) || (rom.Info.MapperID == 25 && rom.Info.SubMapperID == 3)) {
		int ram = std::max(0, rom.SaveRamSize) + std::max(0, rom.WorkRamSize);
		return size >= 0x8000 && size <= 0x40000 && size % 0x4000 == 0 &&
			(ram == 0x2000 || ((vrc6 || IsVrc4(rom)) && ram == 0));
	}
	if(rom.Info.MapperID == 4 && rom.Info.SubMapperID == 0) {
		return size >= 0x8000 && size <= 0x80000 && size % 0x2000 == 0 &&
			std::max(0, rom.SaveRamSize) + std::max(0, rom.WorkRamSize) <= 0x2000;
	}
	return rom.Info.MapperID == 0 && (size == 0x4000 || size == 0x8000);
}

string NesTurboAudioProfile::ProgramImageHash(RomData& rom)
{
	if(rom.Info.MapperID == 0 && rom.PrgRom.size() == 0x4000) {
		vector<uint8_t> mirrored = rom.PrgRom;
		mirrored.insert(mirrored.end(), rom.PrgRom.begin(), rom.PrgRom.end());
		return SHA1::GetHash(mirrored);
	}
	return SHA1::GetHash(rom.PrgRom);
}

std::optional<NesTurboAudioProfile> NesTurboAudioProfile::Find(RomData& rom)
{
	if(rom.Info.Format != RomFormat::Fds && !CanRecord(rom)) {
		return {};
	}
	string imageHash = SHA1::GetHash(rom.RawData);
	auto builtin = Builtin(rom, imageHash);
	if(!CanRecord(rom)) {
		return builtin;
	}
	NesTurboAudioStorage storage(imageHash);
	bool mmc3 = rom.Info.MapperID == 4;
	bool vrc2c = rom.Info.MapperID == 25 && rom.Info.SubMapperID == 3;
	bool vrc4 = IsVrc4(rom);
	bool vrc6 = rom.Info.MapperID == 26;
	bool banked = rom.Info.MapperID == 1 || mmc3 || vrc2c || vrc4 || vrc6;
	if(!storage.IsValid() || storage.Profile().empty() || storage.Profile().size() > (banked ? 131072 : 32768)) {
		return builtin;
	}
	std::istringstream in(storage.Profile());
	string header;
	NesTurboAudioProfile profile;
	profile.Mapper = vrc6 ? NesAudioMapper::Vrc6b : vrc4 ? NesAudioMapper::Vrc4 : vrc2c ? NesAudioMapper::Vrc2c : mmc3 ? NesAudioMapper::Mmc3 :
		banked ? NesAudioMapper::Mmc1 : NesAudioMapper::Linear;
	profile.FileHash = storage.Generation();
	uint32_t address, entry, smb;
	if(!(in >> header >> address >> entry >> smb >> profile.ProgramHash)) {
		return builtin;
	}
	bool buffered = header == "MesenTurboAudio4";
	bool dmc = header == "MesenTurboAudio5";
	bool mmc3Format = header == "MesenTurboAudio6";
	bool vrc2cFormat = header == "MesenTurboAudio7";
	bool vrc4Format = header == "MesenTurboAudio8";
	bool vrc6Format = header == "MesenTurboAudio9";
	bool vrcFormat = vrc2cFormat || vrc4Format || vrc6Format;
	bool analyzed = vrcFormat || mmc3Format || buffered || dmc || header == "MesenTurboAudio3";
	if(vrc6 != vrc6Format || vrc2c != vrc2cFormat || vrc4 != vrc4Format || mmc3 != mmc3Format ||
		(!analyzed && (builtin || header != (banked ? "MesenTurboAudio2" : "MesenTurboAudio1"))) ||
		(address != 0 && (address < 0x8000 || address > 0xFFFC)) ||
		entry < 0x8000 || entry > 0xFFFF || smb > 1 || (banked && smb != 0) ||
		(analyzed && (address != 0 || smb != 0)) ||
		profile.ProgramHash != ProgramImageHash(rom) ||
		!ReadAddresses(in, profile.Inputs, banked) || !ReadAddresses(in, profile.Queues, banked)) {
		return builtin;
	}
	profile.CallAddress = static_cast<uint16_t>(address);
	profile.Entry = static_cast<uint16_t>(entry);
	profile.Smb = smb != 0;
	if(analyzed) {
		profile.Driver = NesTurboAudioDriver::Analyzed;
		if(!ReadAnalyzed(in, profile, rom.PrgRom.size(), banked)) {
			return builtin;
		}
		if(dmc) {
			uint32_t sampleBank, hasOutput;
			if(!(in >> sampleBank >> hasOutput) || hasOutput > 1 || (sampleBank & 0x3FFF) ||
				sampleBank >= rom.PrgRom.size() ||
				(!banked && sampleBank != rom.PrgRom.size() - 0x4000)) {
				return builtin;
			}
			profile.DmcPrgBank = sampleBank;
			buffered = hasOutput != 0;
		}
		if(vrcFormat) {
			unsigned hasDmc;
			if(!(in >> hasDmc) || hasDmc > 1) {
				return builtin;
			}
			if(hasDmc) {
				profile.DmcPrgBank = static_cast<uint32_t>(rom.PrgRom.size() - (vrc6 ? 0x2000 : 0x4000));
			}
		}
		if(mmc3 || vrcFormat) {
			unsigned hasOutput;
			if(!(in >> hasOutput) || hasOutput > 1) {
				return builtin;
			}
			buffered = hasOutput != 0;
		}
		if(vrc4) {
			uint32_t other, offset;
			if(!(in >> other >> offset)) return builtin;
			if(other || offset) {
				if(buffered || other == entry || !ValidRoutine(other, offset, rom.PrgRom.size(), profile.PrgBankSize()) ||
					offset / profile.PrgBankSize() != profile.EntryOffset / profile.PrgBankSize()) return builtin;
				profile.AlternateUpdate = { static_cast<uint16_t>(other), offset };
				if(std::binary_search(profile.Commands.begin(), profile.Commands.end(), *profile.AlternateUpdate)) return builtin;
			}
		}
		if(buffered && !ReadOutputBlock(in, profile, rom.PrgRom.size(), banked)) {
			return builtin;
		}
		profile.EvidenceInvalid = !ReadEvidenceReferences(in, profile);
		if(profile.DmcPrgBank && (profile.EvidenceInvalid || profile.Evidence.empty())) {
			return builtin;
		}
		return profile;
	}
	if(banked && !ReadBanks(in, profile, rom.PrgRom.size())) {
		return {};
	}
	if(profile.Smb && (profile.ProgramHash != SmbPrgHash || address != 0x80E4 || entry != 0xF2D0)) {
		return {};
	}
	for(uint16_t queue : profile.Queues) {
		if(!std::binary_search(profile.Inputs.begin(), profile.Inputs.end(), queue)) {
			return {};
		}
	}
	return profile;
}

bool NesTurboAudioProfile::Save(const string& imageHash, const NesTurboAudioSaveOptions& options)
{
	std::ostringstream out;
	out << (IsVrc6() ? "MesenTurboAudio9\n" : Mapper == NesAudioMapper::Vrc4 ? "MesenTurboAudio8\n" :
		Mapper == NesAudioMapper::Vrc2c ? "MesenTurboAudio7\n" : Mapper == NesAudioMapper::Mmc3 ? "MesenTurboAudio6\n" :
		DmcPrgBank ? "MesenTurboAudio5\n" : OutputBlock ? "MesenTurboAudio4\n" :
		Analyzed() ? "MesenTurboAudio3\n" : Banked() ? "MesenTurboAudio2\n" : "MesenTurboAudio1\n")
		<< CallAddress << ' ' << Entry << ' ' << Smb << ' ' << ProgramHash << '\n';
	for(const vector<uint16_t>* addresses : { &Inputs, &Queues }) {
		out << addresses->size();
		for(uint16_t address : *addresses) {
			out << ' ' << address;
		}
		out << '\n';
	}
	if(Banked()) {
		out << EntryOffset << ' ' << Banks.size() << '\n';
		for(const auto& banks : Banks) {
			for(size_t slot = 0; slot < PrgBankCount(); slot++) {
				out << banks[slot] << (slot + 1 == PrgBankCount() ? '\n' : ' ');
			}
		}
	}
	if(Analyzed()) {
		if(!Banked()) {
			out << EntryOffset << '\n';
		}
		out << VerifiedFrames << ' ' << VerifiedSegments << ' ' << Commands.size() << '\n';
		for(const auto& [address, offset] : Commands) {
			out << address << ' ' << offset << '\n';
		}
		out << DirectWrites.size() << '\n';
		for(const auto& [address, offset] : DirectWrites) {
			out << address << ' ' << offset << '\n';
		}
		out << SharedRam.size();
		for(uint16_t address : SharedRam) {
			out << ' ' << address;
		}
		out << '\n';
	}
	if(IsVrc()) {
		out << DmcPrgBank.has_value() << ' ' << OutputBlock.has_value() << '\n';
	} else if(Mapper == NesAudioMapper::Mmc3) {
		out << OutputBlock.has_value() << '\n';
	} else if(DmcPrgBank) {
		out << *DmcPrgBank << ' ' << OutputBlock.has_value() << '\n';
	}
	if(Mapper == NesAudioMapper::Vrc4) {
		const auto other = AlternateUpdate.value_or(Routine{});
		out << other.first << ' ' << other.second << '\n';
	}
	if(OutputBlock) {
		const auto& [start, stop] = *OutputBlock;
		out << start.first << ' ' << start.second << ' ' << stop.first << ' ' << stop.second << '\n';
	}
	if(!Evidence.empty()) {
		out << "Evidence1 " << ProtectLegacy << ' ' << Evidence.size() << '\n';
		for(const string& hash : Evidence) {
			out << hash << '\n';
		}
	}
	NesTurboAudioStorage storage(imageHash);
	string generation = storage.Save(out.str(), Evidence, options);
	if(generation.empty()) {
		return false;
	}
	FileHash = std::move(generation);
	return true;
}

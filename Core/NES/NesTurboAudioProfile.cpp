#include "pch.h"
#include "NES/NesTurboAudioProfile.h"
#include "NES/RomData.h"
#include "NES/Loaders/RomLoader.h"
#include "Utilities/FolderUtilities.h"
#include "Utilities/VirtualFile.h"
#include "Utilities/sha1.h"
#include <filesystem>
#include <fstream>
#include <mutex>

namespace
{
	constexpr char SmbPrgHash[] = "FEFA1097449A3A11EBF8C6199E905996C5DC8FBD";
	constexpr char SmbFdsPrgHash[] = "3634EB60AD0FBC60A07683CDF98CC6A1701B56A0";

	std::filesystem::path ProfilePath(const string& imageHash)
	{
		return std::filesystem::u8path(FolderUtilities::GetHomeFolder()) / "TurboAudio" / (imageHash + ".txt");
	}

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
			NesTurboAudioProfile::PrgBanks banks;
			if(!(in >> banks[0] >> banks[1]) || banks[0] >= prgSize || banks[1] >= prgSize ||
				(banks[0] & 0x3FFF) || (banks[1] & 0x3FFF) ||
				(!profile.Analyzed() && banks[profile.Entry >= 0xC000] + (profile.Entry & 0x3FFF) != profile.EntryOffset) ||
				(!profile.Banks.empty() && banks <= profile.Banks.back())) {
				return false;
			}
			profile.Banks.push_back(banks);
		}
		return true;
	}

	bool ValidRoutine(uint32_t address, uint32_t offset, size_t prgSize, bool banked)
	{
		return address >= 0x8000 && address <= 0xFFFF && offset < prgSize &&
			(banked ? (offset & 0x3FFF) == (address & 0x3FFF) : offset == (address - 0x8000) % prgSize);
	}

	bool ReadAnalyzed(istream& in, NesTurboAudioProfile& profile, size_t prgSize, bool banked)
	{
		if(banked ? !ReadBanks(in, profile, prgSize) : !(in >> profile.EntryOffset)) {
			return false;
		}
		size_t count;
		if(!ValidRoutine(profile.Entry, profile.EntryOffset, prgSize, banked) ||
			!(in >> profile.VerifiedFrames >> profile.VerifiedSegments >> count) ||
			profile.VerifiedFrames == 0 || profile.VerifiedSegments == 0 || count > NesTurboAudioProfile::MaxCommands) {
			return false;
		}
		for(size_t i = 0; i < count; i++) {
			uint32_t address, offset;
			if(!(in >> address >> offset) || !ValidRoutine(address, offset, prgSize, banked)) {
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
				!((address >= 0x4000 && address <= 0x4013) || address == 0x4015 || address == 0x4017)) {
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
		if(!(in >> start >> startOffset >> stop >> stopOffset) || start == stop ||
			(start == profile.Entry && startOffset == profile.EntryOffset) ||
			!ValidRoutine(start, startOffset, prgSize, banked) || !ValidRoutine(stop, stopOffset, prgSize, banked)) {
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
	std::filesystem::path path = ProfilePath(imageHash);
	std::error_code error;
	bool banked = rom.Info.MapperID == 1;
	if(std::filesystem::file_size(path, error) > (banked ? 131072 : 32768) || error) {
		return builtin;
	}
	std::ifstream in(path, std::ios::binary);
	string header;
	NesTurboAudioProfile profile;
	profile.FileHash = SHA1::GetHash(in);
	in.clear();
	in.seekg(0);
	uint32_t address, entry, smb;
	if(!(in >> header >> address >> entry >> smb >> profile.ProgramHash)) {
		return builtin;
	}
	bool buffered = header == "MesenTurboAudio4";
	bool analyzed = buffered || header == "MesenTurboAudio3";
	if((!analyzed && (builtin || header != (banked ? "MesenTurboAudio2" : "MesenTurboAudio1"))) ||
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
		if(!ReadAnalyzed(in, profile, rom.PrgRom.size(), banked) ||
			(buffered && !ReadOutputBlock(in, profile, rom.PrgRom.size(), banked))) {
			return builtin;
		}
		profile.EvidenceInvalid = !ReadEvidenceReferences(in, profile);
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

TurboAudioResult NesTurboAudioProfile::Register(string filename)
{
	VirtualFile file(filename);
	RomData rom;
	if(!RomLoader::LoadFile(file, rom, false) || rom.Error) {
		return TurboAudioResult::InvalidRom;
	}
	if(Find(rom)) {
		return TurboAudioResult::AlreadyRegistered;
	}
	if(!CanRecord(rom)) {
		return TurboAudioResult::Unsupported;
	}
	if(rom.Info.MapperID == 0 && ProgramImageHash(rom) == SmbPrgHash) {
		NesTurboAudioProfile profile{ 0x8000, 0x80E4, 0xF2D0, SmbPrgHash, true, {}, {}, 0, {} };
		return profile.Save(SHA1::GetHash(rom.RawData)) ? TurboAudioResult::Registered : TurboAudioResult::SaveFailed;
	}
	return TurboAudioResult::NeedsRecording;
}

bool NesTurboAudioProfile::Save(const string& imageHash, const string* expectedFileHash)
{
	namespace fs = std::filesystem;
	static std::mutex saveLock;
	static uint64_t nextTemp = 0;
	std::lock_guard<std::mutex> lock(saveLock);
	fs::path path = ProfilePath(imageHash);
	fs::path temp = path;
	temp += ".tmp-" + std::to_string(std::chrono::system_clock::now().time_since_epoch().count()) +
		"-" + std::to_string(nextTemp++);
	std::error_code error;
	fs::create_directories(path.parent_path(), error);
	if(error) {
		return false;
	}
	auto isCurrentGeneration = [&]() {
		if(!expectedFileHash) {
			return true;
		}
		bool exists = fs::exists(path, error);
		if(error || exists != !expectedFileHash->empty()) {
			return false;
		}
		if(!exists) {
			return true;
		}
		std::ifstream current(path, std::ios::binary);
		return current && fs::file_size(path, error) <= 131072 && !error && SHA1::GetHash(current) == *expectedFileHash;
	};
	if(!isCurrentGeneration()) {
		return false;
	}
	std::ofstream out(temp, std::ios::binary | std::ios::trunc);
	out << (OutputBlock ? "MesenTurboAudio4\n" : Analyzed() ? "MesenTurboAudio3\n" : Banked() ? "MesenTurboAudio2\n" : "MesenTurboAudio1\n")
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
			out << banks[0] << ' ' << banks[1] << '\n';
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
	out.close();
	if(out && isCurrentGeneration()) {
		std::ifstream saved(temp, std::ios::binary);
		if(!saved) {
			fs::remove(temp, error);
			return false;
		}
		string hash = SHA1::GetHash(saved);
		saved.close();
		fs::rename(temp, path, error);
		if(!error) {
			FileHash = std::move(hash);
			return true;
		}
	}
	fs::remove(temp, error);
	return false;
}

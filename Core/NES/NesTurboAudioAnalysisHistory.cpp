#include "pch.h"
#include "NES/NesTurboAudioAnalysis.h"
#include "NES/NesConsole.h"
#include "Shared/Emulator.h"
#include "Utilities/FolderUtilities.h"
#include "Utilities/miniz.h"
#include "Utilities/sha1.h"
#include <filesystem>
#include <fstream>

namespace
{
	constexpr size_t FramesPerBlock = 32;
	constexpr uint32_t MaxBlockBytes = 32 * 1024 * 1024;

	void WriteSize(std::ostream& out, uint32_t size)
	{
		for(unsigned shift = 0; shift < 32; shift += 8) {
			out.put(static_cast<char>(size >> shift));
		}
	}

	uint32_t ReadSize(std::istream& in)
	{
		uint32_t size = 0;
		for(unsigned shift = 0; shift < 32; shift += 8) {
			int byte = in.get();
			if(byte == std::char_traits<char>::eof()) {
				return 0;
			}
			size |= static_cast<uint32_t>(byte) << shift;
		}
		return size;
	}
}

class NesTurboAudioAnalysis::EvidenceBuffer
{
private:
	size_t _position = 0;
	bool _valid = true;

public:
	bool Reading = false;
	vector<uint8_t> Data;

	bool Complete() const { return _valid && (!Reading || _position == Data.size()); }
	bool CanRead(size_t size) const { return _valid && size <= Data.size() - _position; }

	template<typename T>
	void Number(T& value)
	{
		if(Reading) {
			if(!CanRead(sizeof(T))) {
				_valid = false;
				return;
			}
			uint64_t number = 0;
			for(size_t i = 0; i < sizeof(T); i++) {
				number |= static_cast<uint64_t>(Data[_position++]) << (i * 8);
			}
			value = static_cast<T>(number);
		} else {
			for(size_t i = 0; i < sizeof(T); i++) {
				Data.push_back(static_cast<uint8_t>(static_cast<uint64_t>(value) >> (i * 8)));
			}
		}
	}

	void Flag(bool& value)
	{
		uint8_t bit = value;
		Number(bit);
		_valid &= bit <= 1;
		value = bit != 0;
	}

	void Bytes(uint8_t* bytes, size_t size)
	{
		if(Reading) {
			if(!CanRead(size)) {
				_valid = false;
				return;
			}
			std::copy_n(Data.data() + _position, size, bytes);
			_position += size;
		} else if(size != 0) {
			Data.insert(Data.end(), bytes, bytes + size);
		}
	}

	void Text(string& text, bool include)
	{
		uint32_t size = include ? static_cast<uint32_t>(text.size()) : 0;
		Number(size);
		if(size > 65536 || (Reading && !CanRead(size))) {
			_valid = false;
			return;
		}
		if(Reading) {
			text.resize(size);
		}
		Bytes(reinterpret_cast<uint8_t*>(text.data()), size);
	}

	template<typename T, typename Fn>
	void Items(vector<T>& items, uint32_t limit, size_t minimumSize, Fn serialize)
	{
		uint32_t count = static_cast<uint32_t>(items.size());
		Number(count);
		if(count > limit || (Reading && !CanRead(count * minimumSize))) {
			_valid = false;
			return;
		}
		if(Reading) {
			items.resize(count);
		}
		for(auto& item : items) {
			serialize(item);
		}
	}
};

size_t NesTurboAudioAnalysis::TraceSize(const Frame& frame)
{
	return sizeof(Frame) + frame.Accesses.capacity() * sizeof(Access) +
		(frame.Calls.capacity() + frame.Blocks.capacity()) * sizeof(Call) + frame.Audio.capacity();
}

void NesTurboAudioAnalysis::SerializeEvidenceFrame(EvidenceBuffer& buffer, Frame& frame, bool newSegment) const
{
	buffer.Number(frame.Number);
	buffer.Number(frame.StartCycle);
	buffer.Number(frame.Cycles);
	buffer.Flag(newSegment);
	if(buffer.Reading) {
		frame.NewSegment = newSegment;
	}
	buffer.Text(frame.Audio, newSegment);
	buffer.Bytes(frame.StartRam.data(), frame.StartRam.size());
	for(size_t i = 0; i < (_console.HasVrc6Audio() ? 8u : 5u); ++i) {
		buffer.Number(frame.Channels[i]);
	}
	buffer.Items(frame.Accesses, MaxFrameAccesses, 11, [&](Access& access) {
		buffer.Number(access.Cycle);
		buffer.Number(access.Address);
		buffer.Number(access.Type);
		buffer.Number(access.Value);
		buffer.Number(access.Previous);
		buffer.Number(access.PrgOffset);
	});
	auto serializeCall = [&](Call& call) {
		buffer.Number(call.Entry.first);
		buffer.Number(call.Entry.second);
		buffer.Number(call.Stop.first);
		buffer.Number(call.Stop.second);
		buffer.Number(call.Cycle);
		buffer.Number(call.EndCycle);
		buffer.Number(call.BeginAccess);
		buffer.Number(call.EndAccess);
		buffer.Number(call.ApuWrites);
		buffer.Number(call.TonalWrites);
		buffer.Flag(call.Safe);
		buffer.Number(call.Cpu.SP);
		buffer.Number(call.Cpu.A);
		buffer.Number(call.Cpu.X);
		buffer.Number(call.Cpu.Y);
		buffer.Number(call.Cpu.PS);
		const auto kind = NesTurboAudio::MapperKind(_mapper);
		if(kind == NesAudioMapper::Vrc6b) {
			if(buffer.Reading) call.Mapper = VRC6::AudioState{};
			auto& mapper = std::get<VRC6::AudioState>(call.Mapper);
			buffer.Number(mapper.Prg16);
			buffer.Number(mapper.Prg8);
			buffer.Number(mapper.Mode);
			for(auto& bank : call.Banks) buffer.Number(bank);
		} else if(kind == NesAudioMapper::Vrc2c || kind == NesAudioMapper::Vrc4) {
			if(buffer.Reading) call.Mapper = VRC2_4::AudioState{};
			auto& mapper = std::get<VRC2_4::AudioState>(call.Mapper);
			buffer.Number(mapper.Prg0);
			buffer.Number(mapper.Prg1);
			if(kind == NesAudioMapper::Vrc4) buffer.Number(mapper.PrgMode);
			for(auto& bank : call.Banks) buffer.Number(bank);
		} else if(kind == NesAudioMapper::Mmc3) {
			if(buffer.Reading) {
				call.Mapper = MMC3::AudioState{};
			}
			auto& mapper = std::get<MMC3::AudioState>(call.Mapper);
			buffer.Number(mapper.BankSelect);
			buffer.Number(mapper.PrgBank6);
			buffer.Number(mapper.PrgBank7);
			buffer.Number(mapper.RamProtect);
			for(auto& bank : call.Banks) {
				buffer.Number(bank);
			}
		} else if(_mapper) {
			auto& mapper = std::get<MMC1::AudioState>(call.Mapper);
			buffer.Number(mapper.WriteBuffer);
			buffer.Number(mapper.ShiftCount);
			buffer.Number(mapper.ChrReg0);
			buffer.Number(mapper.ChrReg1);
			buffer.Number(mapper.PrgReg);
			buffer.Flag(mapper.WramDisable);
			buffer.Flag(mapper.ChrMode);
			buffer.Flag(mapper.PrgMode);
			buffer.Flag(mapper.SlotSelect);
			buffer.Number(mapper.LastChrReg);
			buffer.Number(mapper.CyclesSinceWrite);
			buffer.Number(call.Banks[0]);
			buffer.Number(call.Banks[1]);
		}
	};
	buffer.Items(frame.Calls, MaxFrameCalls, 38, serializeCall);
	buffer.Items(frame.Blocks, MaxFrameCalls, 38, serializeCall);
}

bool NesTurboAudioAnalysis::ValidateEvidenceFrame(const Frame& frame, size_t prgSize) const
{
	if(!frame.Cycles || (frame.NewSegment == frame.Audio.empty())) {
		return false;
	}
	for(const Access& access : frame.Accesses) {
		if(access.Cycle > frame.Cycles) {
			return false;
		}
		switch(access.Type) {
			case AccessType::ReadRam:
			case AccessType::WriteRam:
				if((access.Address >= 0x800 && !_cartRam) || access.Address != NesTurboAudio::NormalizeRamAddress(access.Address) ||
					!NesTurboAudio::IsDriverRam(access.Address, _cartRam != nullptr)) {
					return false;
				}
				break;
			case AccessType::WriteApu:
				if(!NesTurboAudio::IsSoundWrite(access.Address, _console.HasVrc6Audio()) || (access.PrgOffset != UINT32_MAX && access.PrgOffset >= prgSize)) {
					return false;
				}
				break;
			case AccessType::ReadApuStatus:
				if(access.Address != 0x4015) {
					return false;
				}
				break;
			case AccessType::DmcRead:
				if(_console.HasVrc6Audio() && (access.Address < 0xE000 ||
					access.PrgOffset != prgSize - 0x2000 + (access.Address & 0x1FFF))) return false;
				if(access.Address < 0xC000 || access.PrgOffset >= prgSize ||
					(access.Address & 0x3FFFu) != (access.PrgOffset & 0x3FFFu)) {
					return false;
				}
				break;
			case AccessType::DmcActive:
				if(access.Address != 0x4015 || access.Cycle != 0) {
					return false;
				}
				break;
			case AccessType::InterruptDelay:
				if(!_console.HasVrc6Audio() || _programHash != NesTurboAudio::VideoIrq::MadaraPrg ||
					access.Address < 0x8000 || access.PrgOffset < 7 || access.PrgOffset > 540 ||
					access.Cycle <= access.PrgOffset) return false;
				break;
			case AccessType::MapperWrite:
				if(!NesTurboAudio::IsAudioRegister(_mapper, access.Address)) {
					return false;
				}
				break;
			default:
				// Only frames that passed verification are saved.
				return false;
		}
	}
	auto validCalls = [&](const vector<Call>& calls, bool inlineBlock) {
		return std::all_of(calls.begin(), calls.end(), [&](const Call& call) {
			if(auto* vrc = std::get_if<VRC6::AudioState>(&call.Mapper)) {
				if((vrc->Prg16 != 0xFF && vrc->Prg16 >= prgSize / 0x4000) ||
					(vrc->Prg8 != 0xFF && vrc->Prg8 >= prgSize / 0x2000)) return false;
			}
			if(auto* vrc = std::get_if<VRC2_4::AudioState>(&call.Mapper)) {
				if(vrc->PrgMode > 1 || vrc->Prg0 > 31 || vrc->Prg1 > 31) return false;
			}
			return call.Entry.first >= 0x8000 && call.Entry.second < prgSize && call.Cpu.SP <= 0xFD &&
				call.BeginAccess <= frame.Accesses.size() && call.Cycle <= frame.Cycles &&
				(!call.Safe || (call.EndAccess >= call.BeginAccess && call.EndAccess <= frame.Accesses.size() &&
					call.EndCycle >= call.Cycle && call.EndCycle <= frame.Cycles &&
					(!inlineBlock || (call.Stop.first >= 0x8000 && call.Stop.second < prgSize))));
		});
	};
	return validCalls(frame.Calls, false) && validCalls(frame.Blocks, true);
}

TurboAudioResult NesTurboAudioAnalysis::LoadEvidence(const NesTurboAudioProfile& profile, vector<Frame>& history) const
{
	if(profile.EvidenceInvalid) {
		return TurboAudioResult::VerificationDataUnavailable;
	}
	if(profile.Evidence.empty()) {
		return TurboAudioResult::Registered;
	}
	if(profile.Evidence.size() >= NesTurboAudioProfile::MaxEvidenceFiles) {
		return TurboAudioResult::VerificationHistoryFull;
	}

	const string signature = "MTAE1" + _imageHash + _programHash + static_cast<char>(NesTurboAudio::MapperKind(_mapper));
	const size_t prgSize = _console.GetEmulator()->GetMemory(MemoryType::NesPrgRom).Size;
	size_t bytes = _traceBytes;
	size_t segments = 0;
	NesTurboAudioStorage storage(_imageHash);
	if(!storage.IsValid() || storage.Generation() != profile.FileHash) {
		return TurboAudioResult::VerificationDataUnavailable;
	}
	for(const string& hash : profile.Evidence) {
		auto trace = storage.OpenEvidence(hash, MaxHistoryBytes);
		if(!trace || SHA1::GetHash(*trace) != hash) {
			return TurboAudioResult::VerificationDataUnavailable;
		}
		auto& in = *trace;
		in.clear();
		in.seekg(0);
		string found(signature.size(), '\0');
		if(!in.read(found.data(), found.size()) || found != signature) {
			return TurboAudioResult::VerificationDataUnavailable;
		}

		bool first = true;
		while(in.peek() != std::char_traits<char>::eof()) {
			if(IsCancelled()) {
				return TurboAudioResult::InsufficientTrace;
			}
			uint32_t rawSize = ReadSize(in);
			uint32_t compressedSize = ReadSize(in);
			if(rawSize == 0 || rawSize > MaxBlockBytes || compressedSize == 0 ||
				compressedSize > mz_compressBound(rawSize)) {
				return TurboAudioResult::VerificationDataUnavailable;
			}
			vector<uint8_t> compressed(compressedSize);
			if(!in.read(reinterpret_cast<char*>(compressed.data()), compressed.size())) {
				return TurboAudioResult::VerificationDataUnavailable;
			}
			EvidenceBuffer buffer;
			buffer.Reading = true;
			buffer.Data.resize(rawSize);
			mz_ulong produced = rawSize;
			if(mz_uncompress(buffer.Data.data(), &produced, compressed.data(), compressed.size()) != MZ_OK || produced != rawSize) {
				return TurboAudioResult::VerificationDataUnavailable;
			}
			uint32_t count = 0;
			buffer.Number(count);
			if(count == 0 || count > FramesPerBlock) {
				return TurboAudioResult::VerificationDataUnavailable;
			}
			if(history.size() + count + _frames.size() > MaxHistoryFrames) {
				return TurboAudioResult::VerificationHistoryFull;
			}
			for(uint32_t i = 0; i < count; ++i) {
				Frame frame;
				SerializeEvidenceFrame(buffer, frame, false);
				if((first && !frame.NewSegment) || !ValidateEvidenceFrame(frame, prgSize)) {
					return TurboAudioResult::VerificationDataUnavailable;
				}
				first = false;
				segments += frame.NewSegment;
				bytes += TraceSize(frame);
				if(bytes > MaxHistoryBytes) {
					return TurboAudioResult::VerificationHistoryFull;
				}
				history.push_back(std::move(frame));
			}
			if(!buffer.Complete()) {
				return TurboAudioResult::VerificationDataUnavailable;
			}
		}
		if(first || in.bad()) {
			return TurboAudioResult::VerificationDataUnavailable;
		}
	}
	return history.size() == profile.VerifiedFrames && segments == profile.VerifiedSegments
		? TurboAudioResult::Registered : TurboAudioResult::VerificationDataUnavailable;
}

unique_ptr<NesTurboAudioEvidence> NesTurboAudioAnalysis::SaveEvidence(const vector<size_t>& frames)
{
	auto evidence = std::make_unique<NesTurboAudioEvidence>(_imageHash);
	std::error_code error;
	std::filesystem::create_directories(evidence->Path.parent_path(), error);
	if(error) {
		return {};
	}

	std::ofstream out(evidence->Path, std::ios::binary | std::ios::trunc);
	out << "MTAE1" << _imageHash << _programHash << static_cast<char>(NesTurboAudio::MapperKind(_mapper));
	for(size_t start = 0; out && start < frames.size(); start += FramesPerBlock) {
		if(IsCancelled()) {
			out.setstate(std::ios::failbit);
			break;
		}
		EvidenceBuffer buffer;
		uint32_t count = static_cast<uint32_t>(std::min(FramesPerBlock, frames.size() - start));
		buffer.Number(count);
		for(size_t i = start; i < start + count; ++i) {
			Frame& frame = _frames[frames[i]];
			bool newSegment = i == 0 || frame.NewSegment || frames[i] != frames[i - 1] + 1;
			SerializeEvidenceFrame(buffer, frame, newSegment);
		}
		mz_ulong size = mz_compressBound(buffer.Data.size());
		vector<uint8_t> compressed(size);
		if(!buffer.Complete() || buffer.Data.size() > MaxBlockBytes ||
			mz_compress2(compressed.data(), &size, buffer.Data.data(), buffer.Data.size(), MZ_BEST_SPEED) != MZ_OK) {
			out.setstate(std::ios::failbit);
			break;
		}
		WriteSize(out, static_cast<uint32_t>(buffer.Data.size()));
		WriteSize(out, static_cast<uint32_t>(size));
		out.write(reinterpret_cast<const char*>(compressed.data()), size);
	}
	out.close();
	std::ifstream data(evidence->Path, std::ios::binary);
	if(!out || !data) {
		return {};
	}
	evidence->Hash = SHA1::GetHash(data);
	return evidence;
}

#include "pch.h"
#include "NES/NesTurboAudioStorage.h"
#include "NES/NesTurboAudioProfile.h"
#include "Utilities/FolderUtilities.h"
#include "Utilities/miniz.h"
#include "Utilities/sha1.h"
#include <fstream>
#include <streambuf>

#ifdef _WIN32
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#endif

namespace
{
	namespace fs = std::filesystem;
	constexpr size_t MaxProfileSize = 131072;
	constexpr size_t MaxCoverageSize = NesTurboAudioStorage::MaxCoverageKeys * 22 + 64;
	constexpr char ManifestName[] = "manifest.txt";
	constexpr char ProfileName[] = "profile.txt";
	constexpr char CoverageName[] = "coverage.txt";

	fs::path ProfileFolder()
	{
		return fs::u8path(FolderUtilities::GetSaveFolder()) / "TurboAudio";
	}

	bool IsHash(const string& hash)
	{
		return hash.size() == 40 && hash.find_first_not_of("0123456789ABCDEF") == string::npos;
	}

	string HashText(const string& text)
	{
		std::istringstream input(text);
		return SHA1::GetHash(input);
	}

	fs::path LegacyEvidence(const fs::path& folder, const string& image, const string& hash)
	{
		return folder / (image + "." + hash + ".trace");
	}

	string EvidenceName(const string& hash)
	{
		return "evidence/" + hash + ".trace";
	}

	fs::path TemporaryPath(const fs::path& folder, const string& image)
	{
		static std::atomic_uint64_t serial{0};
#ifdef _WIN32
		auto pid = GetCurrentProcessId();
#else
		auto pid = getpid();
#endif
		auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
		return folder / (".pending-" + image + "-" + std::to_string(pid) + "-" +
			std::to_string(stamp) + "-" + std::to_string(serial++));
	}

	// A stable lock path protects the generation check and rename across processes.
	// It lives beside the TurboAudio directory, so it isn't a per-ROM file.
	class PublishLock
	{
	public:
		explicit PublishLock(const fs::path& path)
		{
#ifdef _WIN32
			_handle = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
#else
			_handle = open(path.c_str(), O_CREAT | O_RDWR | O_CLOEXEC, 0600);
			if(_handle >= 0 && flock(_handle, LOCK_EX | LOCK_NB) != 0) {
				close(_handle);
				_handle = -1;
			}
#endif
		}

		~PublishLock()
		{
#ifdef _WIN32
			if(IsLocked()) { CloseHandle(_handle); }
#else
			if(IsLocked()) { close(_handle); }
#endif
		}

		bool IsLocked() const
		{
#ifdef _WIN32
			return _handle != INVALID_HANDLE_VALUE;
#else
			return _handle >= 0;
#endif
		}

	private:
#ifdef _WIN32
		HANDLE _handle;
#else
		int _handle;
#endif
	};

	bool SyncFile(const fs::path& path)
	{
#ifdef _WIN32
		HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
		if(file == INVALID_HANDLE_VALUE) {
			return false;
		}
		bool synced = FlushFileBuffers(file) != 0;
		CloseHandle(file);
#else
		int file = open(path.c_str(), O_RDWR | O_CLOEXEC);
		if(file < 0) {
			return false;
		}
		bool synced = fsync(file) == 0;
		close(file);
#endif
		return synced;
	}

	bool Publish(const fs::path& temp, const fs::path& path)
	{
#ifdef _WIN32
		return MoveFileExW(temp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
#else
		std::error_code error;
		fs::rename(temp, path, error);
		return !error;
#endif
	}

	bool SyncDirectory(const fs::path& path)
	{
#ifdef _WIN32
		return true; // MoveFileExW above requested a write-through rename.
#else
		int fd = open(path.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
		if(fd < 0) {
			return false;
		}
		bool synced = fsync(fd) == 0;
		close(fd);
		return synced;
#endif
	}

	string ReadFile(const fs::path& path, uint64_t limit)
	{
		std::error_code error;
		auto size = fs::file_size(path, error);
		if(error || size == 0 || size > limit) {
			return {};
		}
		std::ifstream in(path, std::ios::binary);
		string text(static_cast<size_t>(size), '\0');
		return in.read(text.data(), text.size()) && in.peek() == std::char_traits<char>::eof() ? text : string{};
	}

	uint32_t LittleEndian(const uint8_t* bytes, unsigned width)
	{
		uint32_t value = 0;
		for(unsigned i = 0; i < width; ++i) {
			value |= static_cast<uint32_t>(bytes[i]) << (i * 8);
		}
		return value;
	}

	// The evidence payloads are stored in the ZIP. Expose only the bytes of the
	// entry so the existing SHA-1 and block decoder can stream them in place.
	class EntryBuffer final : public std::streambuf
	{
	public:
		EntryBuffer(shared_ptr<std::ifstream> file, uint64_t offset, uint64_t size)
			: _file(std::move(file)), _offset(offset), _size(size) {}

	protected:
		int_type underflow() override
		{
			if(_position >= _size) {
				return traits_type::eof();
			}
			size_t count = static_cast<size_t>(std::min<uint64_t>(_buffer.size(), _size - _position));
			_file->clear();
			_file->seekg(static_cast<std::streamoff>(_offset + _position));
			if(!_file->read(_buffer.data(), count)) {
				return traits_type::eof();
			}
			_position += count;
			setg(_buffer.data(), _buffer.data(), _buffer.data() + count);
			return traits_type::to_int_type(*gptr());
		}

		pos_type seekoff(off_type pos, std::ios_base::seekdir dir, std::ios_base::openmode mode) override
		{
			if(!(mode & std::ios::in) || dir != std::ios::beg || pos < 0 || uint64_t(pos) > _size) {
				return pos_type(off_type(-1));
			}
			setg(nullptr, nullptr, nullptr);
			_position = pos;
			return pos_type(pos);
		}

		pos_type seekpos(pos_type pos, std::ios_base::openmode mode) override
		{
			return seekoff(off_type(pos), std::ios::beg, mode);
		}

	private:
		shared_ptr<std::ifstream> _file;
		uint64_t _offset, _size, _position = 0;
		std::array<char, 16384> _buffer;
	};

	class EntryStream final : public std::istream
	{
	public:
		EntryStream(shared_ptr<std::ifstream> file, uint64_t offset, uint64_t size)
			: std::istream(nullptr), _buffer(std::move(file), offset, size)
		{
			rdbuf(&_buffer);
		}

	private:
		EntryBuffer _buffer;
	};
}

class NesTurboAudioStorage::Archive
{
public:
	explicit Archive(const fs::path& path)
		: _file(std::make_shared<std::ifstream>(path, std::ios::binary | std::ios::ate))
	{
		constexpr size_t EndSize = 22;
		auto length = _file->tellg();
		if(length < std::streamoff(EndSize) || static_cast<uint64_t>(length) > MaxArchiveBytes) {
			return;
		}
		std::array<uint8_t, EndSize> end{};
		// Our archive has no comment or ZIP64 records. Bound the central directory
		// before miniz allocates it.
		if(Read(_file.get(), uint64_t(length) - EndSize, end.data(), end.size()) != end.size() ||
			LittleEndian(end.data(), 4) != 0x06054b50 || LittleEndian(end.data() + 20, 2) != 0 ||
			LittleEndian(end.data() + 10, 2) > NesTurboAudioProfile::MaxEvidenceFiles + 3 ||
			LittleEndian(end.data() + 12, 4) > 131072) {
			return;
		}
		_zip.m_pRead = Read;
		_zip.m_pIO_opaque = _file.get();
		_valid = mz_zip_reader_init(&_zip, uint64_t(length), 0) != 0;
	}

	~Archive()
	{
		if(_valid) {
			mz_zip_reader_end(&_zip);
		}
	}

	string ReadText(const string& name, size_t maxSize)
	{
		mz_zip_archive_file_stat stat{};
		if(!Find(name, maxSize, stat)) {
			return {};
		}
		string text(static_cast<size_t>(stat.m_uncomp_size), '\0');
		return mz_zip_reader_extract_to_mem(&_zip, stat.m_file_index, text.data(), text.size(), 0) ? text : string{};
	}

	unique_ptr<std::istream> OpenStored(const string& name, uint64_t maxSize)
	{
		mz_zip_archive_file_stat stat{};
		std::array<uint8_t, 30> header{};
		if(!Find(name, maxSize, stat) || stat.m_method != 0 || stat.m_comp_size != stat.m_uncomp_size ||
			Read(_file.get(), stat.m_local_header_ofs, header.data(), header.size()) != header.size() ||
			LittleEndian(header.data(), 4) != 0x04034b50 || LittleEndian(header.data() + 8, 2) != 0) {
			return {};
		}
		uint64_t offset = stat.m_local_header_ofs + header.size() +
			LittleEndian(header.data() + 26, 2) + LittleEndian(header.data() + 28, 2);
		if(offset > _zip.m_central_directory_file_ofs || stat.m_comp_size > _zip.m_central_directory_file_ofs - offset) {
			return {};
		}
		return std::make_unique<EntryStream>(_file, offset, stat.m_uncomp_size);
	}

	bool CopyStored(mz_zip_archive& output, const string& name)
	{
		mz_zip_archive_file_stat stat{};
		return Find(name, MaxArchiveBytes, stat) && stat.m_method == 0 &&
			mz_zip_writer_add_from_zip_reader(&output, &_zip, stat.m_file_index);
	}

private:
	shared_ptr<std::ifstream> _file;
	mz_zip_archive _zip{};
	bool _valid = false;

	bool Find(const string& name, uint64_t maxSize, mz_zip_archive_file_stat& stat)
	{
		if(!_valid) {
			return false;
		}
		int index = mz_zip_reader_locate_file(&_zip, name.c_str(), nullptr, MZ_ZIP_FLAG_CASE_SENSITIVE);
		return index >= 0 && mz_zip_reader_file_stat(&_zip, index, &stat) && stat.m_uncomp_size > 0 &&
			stat.m_uncomp_size <= maxSize && !mz_zip_reader_is_file_encrypted(&_zip, index);
	}

	static size_t Read(void* file, mz_uint64 offset, void* data, size_t size)
	{
		auto& in = *static_cast<std::ifstream*>(file);
		in.clear();
		in.seekg(static_cast<std::streamoff>(offset));
		in.read(static_cast<char*>(data), size);
		return static_cast<size_t>(in.gcount());
	}
};

NesTurboAudioEvidence::NesTurboAudioEvidence(const string& imageHash)
	: Path(TemporaryPath(ProfileFolder(), imageHash))
{
}

NesTurboAudioEvidence::~NesTurboAudioEvidence()
{
	std::error_code error;
	fs::remove(Path, error);
}

NesTurboAudioStorage::NesTurboAudioStorage(const string& imageHash)
	: _imageHash(imageHash), _folder(ProfileFolder())
{
	auto zip = _folder / (imageHash + ".zip");
	auto legacy = _folder / (imageHash + ".txt");
	std::error_code error;
	if(fs::exists(zip, error)) {
		_archive = std::make_unique<Archive>(zip);
		string manifest = _archive->ReadText(ManifestName, 256);
		string tag, image;
		std::istringstream in(manifest);
		if(!(in >> tag >> image >> _profileHash >> _coverageHash) ||
			tag != "MesenTurboAudioZip1" || image != imageHash ||
			!IsHash(_profileHash) || !IsHash(_coverageHash) || !(in >> std::ws).eof()) {
			return;
		}
		_profile = _archive->ReadText(ProfileName, MaxProfileSize);
		if(_profile.empty() || HashText(_profile) != _profileHash) {
			_profile.clear();
			return;
		}
		_generation = HashText(manifest);
	} else if(!error && fs::exists(legacy, error)) {
		_profile = ReadFile(legacy, MaxProfileSize);
		if(_profile.empty()) {
			return;
		}
		_profileHash = _generation = HashText(_profile);
	}
	_valid = !error;
}

NesTurboAudioStorage::~NesTurboAudioStorage() = default;

std::set<uint64_t> NesTurboAudioStorage::ReadCoverage() const
{
	if(!_valid || _generation.empty()) {
		return {};
	}
	string text = _archive ? _archive->ReadText(CoverageName, MaxCoverageSize) :
		ReadFile(_folder / (_imageHash + ".auto"), MaxCoverageSize);
	if(_archive && HashText(text) != _coverageHash) {
		return {};
	}
	std::istringstream in(text);
	string version, profileHash;
	size_t count;
	if(!(in >> version >> profileHash >> count) || version != "Coverage1" || profileHash != _profileHash || count > MaxCoverageKeys) {
		return {};
	}
	std::set<uint64_t> keys;
	while(count--) {
		uint64_t key;
		if(!(in >> key) || !keys.insert(key).second) {
			return {};
		}
	}
	return (in >> std::ws).eof() ? std::move(keys) : std::set<uint64_t>{};
}

unique_ptr<std::istream> NesTurboAudioStorage::OpenEvidence(const string& hash, uint64_t maxSize) const
{
	if(!_valid || !IsHash(hash)) {
		return {};
	}
	if(_archive) {
		return _archive->OpenStored(EvidenceName(hash), maxSize);
	}
	auto path = LegacyEvidence(_folder, _imageHash, hash);
	std::error_code error;
	auto size = fs::file_size(path, error);
	if(error || size == 0 || size > maxSize) {
		return {};
	}
	auto in = std::make_unique<std::ifstream>(path, std::ios::binary);
	return *in ? std::move(in) : nullptr;
}

string NesTurboAudioStorage::Save(const string& profile, const vector<string>& evidence, const NesTurboAudioSaveOptions& options)
{
	auto cancelled = [&]() { return options.Cancelled && options.Cancelled->load(); };
	if(!_valid || cancelled() || profile.empty() || profile.size() > MaxProfileSize ||
		(options.ExpectedHash && _generation != *options.ExpectedHash) ||
		evidence.size() > NesTurboAudioProfile::MaxEvidenceFiles) {
		return {};
	}
	auto coverage = options.Coverage ? *options.Coverage : ReadCoverage();
	if(coverage.size() > MaxCoverageKeys) {
		return {};
	}
	string profileHash = HashText(profile);
	std::ostringstream outCoverage;
	outCoverage << "Coverage1 " << profileHash << ' ' << coverage.size() << '\n';
	for(auto key : coverage) {
		outCoverage << key << '\n';
	}
	string coverageText = outCoverage.str();
	string manifest = "MesenTurboAudioZip1\n" + _imageHash + "\n" + profileHash + "\n" + HashText(coverageText) + "\n";
	std::error_code error;
	fs::create_directories(_folder, error);
	if(error) {
		return {};
	}
	NesTurboAudioEvidence temporary(_imageHash);
	std::vector<fs::path> migrated;
	mz_zip_archive zip{};
	if(!mz_zip_writer_init_file(&zip, temporary.Path.u8string().c_str(), 0)) {
		return {};
	}
	auto addText = [&](const char* name, const string& text) {
		return mz_zip_writer_add_mem(&zip, name, text.data(), text.size(), MZ_NO_COMPRESSION);
	};
	bool ok = addText(ManifestName, manifest) && addText(ProfileName, profile) && addText(CoverageName, coverageText);
	for(const auto& hash : evidence) {
		if(!ok || cancelled() || !IsHash(hash) || zip.m_archive_size > MaxArchiveBytes) {
			ok = false;
			break;
		}
		bool added = options.Evidence && hash == options.Evidence->Hash;
		string name = EvidenceName(hash);
		if(_archive && !added) {
			ok = _archive->CopyStored(zip, name);
		} else {
			auto source = added ? options.Evidence->Path : LegacyEvidence(_folder, _imageHash, hash);
			auto size = fs::file_size(source, error);
			ok = !error && size <= MaxArchiveBytes - zip.m_archive_size &&
				mz_zip_writer_add_file(&zip, name.c_str(), source.u8string().c_str(), nullptr, 0, MZ_NO_COMPRESSION);
			if(ok && !added) {
				migrated.push_back(source);
			}
		}
	}
	ok = ok && !cancelled() && mz_zip_writer_finalize_archive(&zip);
	ok = mz_zip_writer_end(&zip) && ok;
	if(!ok) {
		return {};
	}
	{
		Archive check(temporary.Path);
		if(check.ReadText(ManifestName, 256) != manifest || check.ReadText(ProfileName, MaxProfileSize) != profile ||
			check.ReadText(CoverageName, MaxCoverageSize) != coverageText) {
			return {};
		}
		for(const auto& hash : evidence) {
			auto in = check.OpenStored(EvidenceName(hash), MaxArchiveBytes);
			if(cancelled() || !in || SHA1::GetHash(*in) != hash) {
				return {};
			}
		}
	}
	if(!SyncFile(temporary.Path) || cancelled()) {
		return {};
	}

	PublishLock lock(_folder.parent_path() / ".turbo-audio.lock");
	if(!lock.IsLocked()) {
		return {};
	}
	{
		NesTurboAudioStorage current(_imageHash);
		if(!current.IsValid() || current.Generation() != _generation || cancelled()) {
			return {};
		}
	} // Close the current archive handle before replace on Windows.
	auto path = _folder / (_imageHash + ".zip");
	bool migrate = !_archive && !_generation.empty();
	_archive.reset();
	{
		// Serialize only the final rename with turning analysis off. Building
		// and validating the archive never blocks the frontend on this lock.
		std::unique_lock<std::mutex> publish;
		if(options.PublishMutex) publish = std::unique_lock<std::mutex>(*options.PublishMutex);
		if(cancelled() || !Publish(temporary.Path, path)) {
			return {};
		}
	}
	const bool durable = SyncDirectory(_folder);
	if(migrate && durable) {
		for(const auto& file : migrated) {
			fs::remove(file, error);
		}
		fs::remove(_folder / (_imageHash + ".auto"), error);
		fs::remove(_folder / (_imageHash + ".txt"), error);
	}
	return HashText(manifest);
}

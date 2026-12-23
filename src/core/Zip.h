// Montage — reading zip archives (stored and deflated entries, Zip64 sizes),
// and gzipped tar archives, for model downloads that come packed: the
// inflater follows RFC 1951 and every entry is checked against its CRC-32.
// And writing small zip archives of stored entries (an XLSX workbook's parts).
#pragma once

#include <cstddef>
#include <cstdint>
#include <iosfwd>
#include <string>
#include <vector>

namespace montage {

// Raw DEFLATE data (no zlib or gzip header) inflated onto `out`; false if it
// is malformed or ends early. `expected` reserves room when it is known; `limit` (0: none) is the most it may make.
bool inflateRaw(const uint8_t* data, size_t size, std::string& out, size_t expected = 0, size_t limit = 0);

uint32_t crc32(const void* data, size_t size, uint32_t crc = 0);

// A gzip file's contents (RFC 1952, one member), checked against its CRC-32 and length; `limit` (0: none) is the most
// it may make.
bool gunzip(const std::string& gz, std::string& out, std::string* error = nullptr, size_t limit = 0);

// The regular files in a tar archive (POSIX ustar, with GNU long names): each name without a leading "./", and
// where its bytes are in `tar`. Empty if it is not a tar archive.
struct TarEntry {
    std::string name;
    size_t offset = 0, size = 0;
};
std::vector<TarEntry> tarEntries(const std::string& tar);

class ZipReader {
public:
    // The archive's bytes (kept); false if it is not a zip.
    bool open(std::string bytes);
    bool openFile(const std::string& path);

    struct Entry {
        std::string name;
        uint16_t method = 0;  // 0 stored, 8 deflated
        uint32_t crc = 0;
        uint64_t compressedSize = 0, size = 0, headerOffset = 0;
    };
    const std::vector<Entry>& entries() const { return entries_; }
    const Entry* find(const std::string& name) const;
    // An entry's contents, checked against its CRC; false (with a reason) if it cannot be read.
    bool read(const Entry& e, std::string& out, std::string* error = nullptr) const;
    // A compressed entry larger than this is refused when it grew more than 16 times (a zip bomb: hours of sound or
    // picture do not). A stored one is no larger than the archive.
    static constexpr uint64_t kLargestInflated = uint64_t(1) << 30;
    void setLargestInflated(uint64_t bytes) { largestInflated_ = bytes; }  // (for tests)
    bool read(const std::string& name, std::string& out, std::string* error = nullptr) const;

private:
    std::string bytes_;
    std::vector<Entry> entries_;
    uint64_t largestInflated_ = kLargestInflated;
};

// A zip archive of stored (uncompressed) entries, names in UTF-8, built in memory or, given a stream, written to it
// an entry at a time (only the names and checksums kept). `align` (when more than 1): the entry's data starts at a
// multiple of it from the archive's start (USDZ's packages want 64).
class ZipWriter {
public:
    explicit ZipWriter(std::ostream* to = nullptr) : to_(to) {}
    void add(const std::string& name, const std::string& data, size_t align = 0);
    std::string finish();  // the archive's bytes (written to the stream instead, if given; the writer is empty again)
    // False once the archive holds more than a zip without its 64-bit extension can (4 GiB, 65,535 entries) or the
    // stream would not take it: what was written is not a whole archive.
    bool ok() const { return ok_; }

private:
    struct Item {
        std::string name;
        uint32_t crc = 0, size = 0, offset = 0;
    };
    void flush();
    std::ostream* to_ = nullptr;
    uint64_t flushed_ = 0;  // (bytes already written to the stream)
    bool ok_ = true;
    std::string out_;
    std::vector<Item> items_;
};

}  // namespace montage

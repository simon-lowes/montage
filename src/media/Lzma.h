// Montage — an LZMA decoder (the "LZMA1" stream: a range coder over literals and matches,
// set by its five property bytes), for the frames of Magic Lantern Video files compressed after recording.
// Decoding only, into a buffer of the size the file records; a stream that runs past its data, refers to bytes before
// its start or holds bad properties is refused.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace montage {

// Decodes `size` bytes of LZMA data, whose properties are `props` (5 bytes: lc/lp/pb, then the dictionary size), into
// `out`, which is given `outSize` bytes. It stops at `outSize`, or at the stream's end marker if that comes first
// (then false unless `outSize` was reached too). False with the reason for data it cannot decode.
bool lzmaDecode(const uint8_t* props, const uint8_t* data, size_t size, std::vector<uint8_t>& out, size_t outSize,
                std::string* error = nullptr);

}  // namespace montage

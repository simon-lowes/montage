#pragma once

#include <string>

// HLSL compiled by Direct3D's own compiler, as Qt compiles it on Windows: whether it took it, and what it said.
std::string compileForDirect3D(const std::string& source, const std::string& entry, const std::string& profile, bool* compiled);

// SPDX-License-Identifier: GPL-3.0-or-later
#include "ResourceProbe.h"
#include "core/PathUtil.h"
#include "core/Writer.h"

#include <NifFile.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <sstream>
#include <string>

namespace AutoSlide
{
	ProbeResult ResourceProbe::ProbeArchiveNif(const std::string& relNifPath)
	{
		ProbeResult res;

		const std::string normPath = PathUtil::NormalizeMeshRelPath(relNifPath);
		if (normPath.empty()) {
			return res;
		}

		RE::BSResourceNiBinaryStream stream(normPath.c_str());
		if (!stream.good() || !stream.stream) {
			return res;
		}

		res.existsInVfs = true;

		constexpr std::uint64_t kMaxProbeBytes = 64ULL * 1024ULL * 1024ULL;
		constexpr std::uint64_t kChunkBytes = 64ULL * 1024ULL;
		std::string buffer;
		std::array<char, kChunkBytes> chunk{};

		{
			std::uint64_t readBytes = 0;
			const auto err = stream.stream->DoRead(chunk.data(), chunk.size(), readBytes);
			if (readBytes == 0 || (err != RE::BSResource::ErrorCode::kNone && readBytes == 0)) {
				return res;
			}
			buffer.append(chunk.data(), static_cast<std::size_t>(readBytes));

			// Fast early-out: if the NIF header (within first 64 KB) is valid and has no "BODYTRI" string,
			// we don't need to read the rest of the archive entry.
			try {
				std::istringstream hdrIss(buffer, std::ios::in | std::ios::binary);
				nifly::NiHeader hdr;
				nifly::NiIStream nifStream(&hdrIss, &hdr);
				hdr.Get(nifStream);
				if (hdr.IsValid() && !hdrIss.fail() && hdr.GetVersion().File() >= nifly::V20_1_0_1) {
					if (hdr.FindStringId("BODYTRI") == nifly::NIF_NPOS) {
						return res;
					}
				}
			} catch (...) {
			}

			if (err != RE::BSResource::ErrorCode::kNone) {
				// Reached EOF or error within first chunk; inspect what we have.
			} else {
				while (buffer.size() < kMaxProbeBytes) {
					readBytes = 0;
					const auto nextErr = stream.stream->DoRead(chunk.data(), chunk.size(), readBytes);
					if (readBytes > 0) {
						buffer.append(chunk.data(), static_cast<std::size_t>(readBytes));
					}
					if (nextErr != RE::BSResource::ErrorCode::kNone || readBytes == 0) {
						break;
					}
				}
			}
		}

		if (buffer.empty()) {
			return res;
		}

		std::istringstream iss(buffer, std::ios::in | std::ios::binary);
		const NifQuickMeta meta = Writer::InspectNifStream(iss, false, true);
		if (meta.hasBodyTri) {
			res.hasBodyTri = true;
			res.bodyTriPath = meta.bodyTriPath;
			const std::string fullTri = PathUtil::NormalizeMeshRelPath(meta.bodyTriPath);
			RE::BSResourceNiBinaryStream triStream(fullTri.c_str());
			res.hasTriFile = triStream.good();
		}

		return res;
	}

	ArchiveConformReadStatus ResourceProbe::ReadArchiveNifForConform(
		const std::string& relNifPath,
		std::string& outBytes,
		ProbeResult* outProbe)
	{
		outBytes.clear();
		if (outProbe) {
			*outProbe = ProbeResult{};
		}

		const std::string normPath = PathUtil::NormalizeMeshRelPath(relNifPath);
		if (normPath.empty()) {
			return ArchiveConformReadStatus::NotFound;
		}

		RE::BSResourceNiBinaryStream stream(normPath.c_str());
		if (!stream.good() || !stream.stream) {
			return ArchiveConformReadStatus::NotFound;
		}

		if (outProbe) {
			outProbe->existsInVfs = true;
		}

		constexpr std::uint64_t kMaxProbeBytes = 64ULL * 1024ULL * 1024ULL;
		constexpr std::uint64_t kChunkBytes = 64ULL * 1024ULL;
		std::string buffer;
		std::array<char, kChunkBytes> chunk{};

		std::uint64_t readBytes = 0;
		const auto err = stream.stream->DoRead(chunk.data(), chunk.size(), readBytes);
		if (readBytes == 0) {
			return ArchiveConformReadStatus::NotEligible;
		}
		buffer.append(chunk.data(), static_cast<std::size_t>(readBytes));

		bool headerHasBodyTri = false;
		try {
			std::istringstream hdrIss(buffer, std::ios::in | std::ios::binary);
			nifly::NiHeader hdr;
			nifly::NiIStream nifStream(&hdrIss, &hdr);
			hdr.Get(nifStream);
			if (!hdr.IsValid() || hdrIss.fail() || !hdr.GetVersion().IsSSE()) {
				return ArchiveConformReadStatus::NotEligible;
			}

			bool hasSkinPartition = false;
			const std::uint32_t numBlocks = hdr.GetNumBlocks();
			for (std::uint32_t i = 0; i < numBlocks; ++i) {
				if (hdr.GetBlockTypeStringById(i) == "NiSkinPartition") {
					hasSkinPartition = true;
					break;
				}
			}
			if (!hasSkinPartition) {
				return ArchiveConformReadStatus::NotEligible;
			}

			if (hdr.GetVersion().File() >= nifly::V20_1_0_1) {
				headerHasBodyTri = (hdr.FindStringId("BODYTRI") != nifly::NIF_NPOS);
			}
		} catch (...) {
			return ArchiveConformReadStatus::NotEligible;
		}

		if (err == RE::BSResource::ErrorCode::kNone) {
			while (buffer.size() < kMaxProbeBytes) {
				readBytes = 0;
				const auto nextErr = stream.stream->DoRead(chunk.data(), chunk.size(), readBytes);
				if (readBytes > 0) {
					buffer.append(chunk.data(), static_cast<std::size_t>(readBytes));
				}
				if (nextErr != RE::BSResource::ErrorCode::kNone || readBytes == 0) {
					break;
				}
			}
		}

		if (headerHasBodyTri) {
			std::istringstream iss(buffer, std::ios::in | std::ios::binary);
			const NifQuickMeta meta = Writer::InspectNifStream(iss, false, true);
			if (meta.hasBodyTri) {
				const std::string fullTri = PathUtil::NormalizeMeshRelPath(meta.bodyTriPath);
				RE::BSResourceNiBinaryStream triStream(fullTri.c_str());
				const bool hasTri = triStream.good();
				if (outProbe) {
					outProbe->hasBodyTri = true;
					outProbe->bodyTriPath = meta.bodyTriPath;
					outProbe->hasTriFile = hasTri;
				}
				if (hasTri) {
					return ArchiveConformReadStatus::AlreadyMorphed;
				}
			}
		}

		outBytes = std::move(buffer);
		return ArchiveConformReadStatus::Eligible;
	}
}

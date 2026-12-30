// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/Fingerprint.h"
#include "core/Catalog.h"
#include "core/PathUtil.h"

#include <array>
#include <cstring>
#include <sstream>

namespace AutoSlide
{
	namespace
	{
		class Sha256
		{
		public:
			void Update(const std::uint8_t* data, std::size_t len)
			{
				for (std::size_t i = 0; i < len; ++i) {
					buffer_[bufferLen_++] = data[i];
					if (bufferLen_ == 64) {
						Transform();
						bitLen_ += 512;
						bufferLen_ = 0;
					}
				}
			}

			void Update(std::string_view sv)
			{
				Update(reinterpret_cast<const std::uint8_t*>(sv.data()), sv.size());
			}

			std::array<std::uint8_t, 32> Final()
			{
				std::size_t i = bufferLen_;
				if (bufferLen_ < 56) {
					buffer_[i++] = 0x80;
					while (i < 56) {
						buffer_[i++] = 0x00;
					}
				} else {
					buffer_[i++] = 0x80;
					while (i < 64) {
						buffer_[i++] = 0x00;
					}
					Transform();
					std::memset(buffer_.data(), 0, 56);
				}

				bitLen_ += static_cast<std::uint64_t>(bufferLen_) * 8ULL;
				for (int j = 0; j < 8; ++j) {
					buffer_[63 - j] = static_cast<std::uint8_t>((bitLen_ >> (j * 8)) & 0xFF);
				}
				Transform();

				std::array<std::uint8_t, 32> out{};
				for (int j = 0; j < 8; ++j) {
					out[static_cast<std::size_t>(j * 4 + 0)] = static_cast<std::uint8_t>((state_[j] >> 24) & 0xFF);
					out[static_cast<std::size_t>(j * 4 + 1)] = static_cast<std::uint8_t>((state_[j] >> 16) & 0xFF);
					out[static_cast<std::size_t>(j * 4 + 2)] = static_cast<std::uint8_t>((state_[j] >> 8) & 0xFF);
					out[static_cast<std::size_t>(j * 4 + 3)] = static_cast<std::uint8_t>((state_[j] >> 0) & 0xFF);
				}
				return out;
			}

		private:
			static constexpr std::uint32_t RotR(std::uint32_t x, std::uint32_t n) noexcept
			{
				return (x >> n) | (x << (32 - n));
			}

			void Transform()
			{
				static constexpr std::array<std::uint32_t, 64> K = {
					0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
					0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
					0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
					0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
					0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
					0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
					0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
					0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2
				};

				std::array<std::uint32_t, 64> m{};
				for (int i = 0, j = 0; i < 16; ++i, j += 4) {
					m[i] = (static_cast<std::uint32_t>(buffer_[j]) << 24) |
					       (static_cast<std::uint32_t>(buffer_[j + 1]) << 16) |
					       (static_cast<std::uint32_t>(buffer_[j + 2]) << 8) |
					       (static_cast<std::uint32_t>(buffer_[j + 3]));
				}
				for (int i = 16; i < 64; ++i) {
					const std::uint32_t s0 = RotR(m[i - 15], 7) ^ RotR(m[i - 15], 18) ^ (m[i - 15] >> 3);
					const std::uint32_t s1 = RotR(m[i - 2], 17) ^ RotR(m[i - 2], 19) ^ (m[i - 2] >> 10);
					m[i] = m[i - 16] + s0 + m[i - 7] + s1;
				}

				auto a = state_[0];
				auto b = state_[1];
				auto c = state_[2];
				auto d = state_[3];
				auto e = state_[4];
				auto f = state_[5];
				auto g = state_[6];
				auto h = state_[7];

				for (int i = 0; i < 64; ++i) {
					const std::uint32_t S1 = RotR(e, 6) ^ RotR(e, 11) ^ RotR(e, 25);
					const std::uint32_t ch = (e & f) ^ ((~e) & g);
					const std::uint32_t temp1 = h + S1 + ch + K[i] + m[i];
					const std::uint32_t S0 = RotR(a, 2) ^ RotR(a, 13) ^ RotR(a, 22);
					const std::uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
					const std::uint32_t temp2 = S0 + maj;

					h = g;
					g = f;
					f = e;
					e = d + temp1;
					d = c;
					c = b;
					b = a;
					a = temp1 + temp2;
				}

				state_[0] += a;
				state_[1] += b;
				state_[2] += c;
				state_[3] += d;
				state_[4] += e;
				state_[5] += f;
				state_[6] += g;
				state_[7] += h;
			}

			std::array<std::uint8_t, 64> buffer_{};
			std::size_t bufferLen_ = 0;
			std::uint64_t bitLen_ = 0;
			std::array<std::uint32_t, 8> state_ = {
				0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
				0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19
			};
		};

		void AppendFileStamp(std::ostringstream& oss, const std::filesystem::path& path)
		{
			std::error_code ec;
			const auto sz = std::filesystem::file_size(path, ec);
			const auto wt = std::filesystem::last_write_time(path, ec);
			oss << (ec ? 0ULL : static_cast<unsigned long long>(sz)) << ':'
			    << (ec ? 0LL : static_cast<long long>(wt.time_since_epoch().count())) << '|';
		}
	}

	std::string Fingerprint::Sha256Hex(std::string_view data)
	{
		Sha256 ctx;
		ctx.Update(data);
		const auto digest = ctx.Final();

		static constexpr char hex[] = "0123456789abcdef";
		std::string out;
		out.resize(64);
		for (std::size_t i = 0; i < 32; ++i) {
			out[i * 2 + 0] = hex[(digest[i] >> 4) & 0x0F];
			out[i * 2 + 1] = hex[digest[i] & 0x0F];
		}
		return out;
	}

	std::string Fingerprint::Sha256Hex16(std::string_view data)
	{
		return Sha256Hex(data).substr(0, 16);
	}

	std::string Fingerprint::ComputeUnitFingerprint(
		const CatalogSetEntry& setEntry,
		const std::filesystem::path& projectPath,
		const std::string& presetName,
		const PresetCollection* presets,
		const BuildSelection* buildSelection,
		bool buildTriMorphs,
		const std::vector<SliderDefault>& sliderDefaults)
	{
		std::ostringstream oss;
		oss << "v1|" << setEntry.name << '|' << setEntry.outputStem << '|';
		oss << (setEntry.genWeights ? '1' : '0')
		    << (setEntry.preventMorphFile ? '1' : '0')
		    << (setEntry.keepZappedShapes ? '1' : '0')
		    << (buildTriMorphs ? '1' : '0') << '|';

		AppendFileStamp(oss, PathUtil::Utf8Path(setEntry.sourceFile));

		if (!setEntry.dataFolder.empty() && !setEntry.inputFile.empty()) {
			auto inputNif = projectPath / "ShapeData" / PathUtil::Utf8Path(setEntry.dataFolder) / PathUtil::Utf8Path(setEntry.inputFile);
			AppendFileStamp(oss, inputNif);
		}

		oss << "preset=" << presetName << '|';
		if (presets && !presetName.empty()) {
			for (const auto& sliderName : setEntry.sliderNames) {
				float big = 0.0f;
				float small = 0.0f;
				bool hasBig = const_cast<PresetCollection*>(presets)->GetBigPreset(presetName, sliderName, big);
				bool hasSmall = const_cast<PresetCollection*>(presets)->GetSmallPreset(presetName, sliderName, small);
				if (hasBig || hasSmall) {
					oss << sliderName << '=' << (hasBig ? big : -9999.0f) << ',' << (hasSmall ? small : -9999.0f) << ';';
				}
			}
		}

		oss << "|zaps=";
		if (buildSelection) {
			auto* bs = const_cast<BuildSelection*>(buildSelection);
			for (const auto& sliderName : setEntry.sliderNames) {
				if (bs->HasZapChoice(setEntry.name, sliderName)) {
					oss << sliderName << '=' << (bs->GetZapChoice(setEntry.name, sliderName) ? '1' : '0') << ';';
				}
			}
		}

		// Only there if it applies, so that everything else keeps the fingerprint it was built with.
		if (!sliderDefaults.empty()) {
			oss << "|defaults=";
			for (const auto& def : sliderDefaults) {
				oss << def.name << '=' << def.big << ',' << def.small << ';';
			}
		}

		return Sha256Hex16(oss.str());
	}

	std::string Fingerprint::ComputeReferenceBodyFingerprint(
		const CatalogSetEntry& bodyEntry,
		const std::filesystem::path& projectPath)
	{
		std::ostringstream oss;
		oss << "ref-v1|" << bodyEntry.name << '|' << bodyEntry.outputStem << '|';
		AppendFileStamp(oss, PathUtil::Utf8Path(bodyEntry.sourceFile));
		if (!bodyEntry.dataFolder.empty() && !bodyEntry.inputFile.empty()) {
			auto inputNif = projectPath / "ShapeData" / PathUtil::Utf8Path(bodyEntry.dataFolder) / PathUtil::Utf8Path(bodyEntry.inputFile);
			AppendFileStamp(oss, inputNif);
		}
		return Sha256Hex16(oss.str());
	}

	std::string Fingerprint::ComputeConformFingerprint(
		std::string_view outputStem,
		std::string_view refFp,
		float proximityRadius,
		int maxResults,
		int smoothIterations,
		float smoothStrength,
		std::string_view presetName,
		const PresetCollection* presets,
		const std::vector<std::string>* refSliderNames)
	{
		std::ostringstream oss;
		oss << "conform-v1|" << outputStem << '|' << refFp << '|'
		    << proximityRadius << '|' << maxResults << '|'
		    << smoothIterations << '|' << smoothStrength << "|preset=" << presetName << '|';
		if (presets && !presetName.empty() && refSliderNames) {
			const std::string pname(presetName);
			for (const auto& sn : *refSliderNames) {
				float big = 0.0f;
				float small = 0.0f;
				const bool hb = const_cast<PresetCollection*>(presets)->GetBigPreset(pname, sn, big);
				const bool hs = const_cast<PresetCollection*>(presets)->GetSmallPreset(pname, sn, small);
				if (hb || hs) {
					oss << sn << '=' << (hb ? big : -9999.0f) << ',' << (hs ? small : -9999.0f) << ';';
				}
			}
		}
		return Sha256Hex16(oss.str());
	}

	std::string Fingerprint::FormatMarker(std::string_view fpHex16, bool presetBaked)
	{
		return "v1;fp=" + std::string(fpHex16) + (presetBaked ? ";baked" : "");
	}

	std::optional<std::string> Fingerprint::ParseMarker(std::string_view marker)
	{
		constexpr std::string_view prefix = "v1;fp=";
		if (marker.rfind(prefix, 0) != 0) {
			return std::nullopt;
		}
		auto fp = marker.substr(prefix.size());
		fp = fp.substr(0, fp.find(';'));
		if (fp.empty()) {
			return std::nullopt;
		}
		return std::string(fp);
	}

	bool Fingerprint::MarkerHasBakedPreset(std::string_view marker)
	{
		return marker.ends_with(";baked");
	}
}

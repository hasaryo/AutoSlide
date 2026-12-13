/*
AutoSlide
See the included LICENSE file (GPL-3.0-or-later)
*/

// Minimal wxWidgets replacement for headless BodySlide C++23 port.

#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>

#include <algorithm>
#include <cctype>
#include <cstdarg>
#include <cstdio>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#ifndef _
#define _(x) (x)
#endif

namespace autoslide_wx
{
	inline std::wstring Utf8ToWide(std::string_view str)
	{
		if (str.empty()) {
			return {};
		}
		int needed = ::MultiByteToWideChar(CP_UTF8, 0, str.data(), static_cast<int>(str.size()), nullptr, 0);
		if (needed <= 0) {
			return {};
		}
		std::wstring wide(static_cast<size_t>(needed), L'\0');
		::MultiByteToWideChar(CP_UTF8, 0, str.data(), static_cast<int>(str.size()), wide.data(), needed);
		return wide;
	}

	inline std::string WideToUtf8(std::wstring_view wstr)
	{
		if (wstr.empty()) {
			return {};
		}
		int needed = ::WideCharToMultiByte(CP_UTF8, 0, wstr.data(), static_cast<int>(wstr.size()), nullptr, 0, nullptr, nullptr);
		if (needed <= 0) {
			return {};
		}
		std::string utf8(static_cast<size_t>(needed), '\0');
		::WideCharToMultiByte(CP_UTF8, 0, wstr.data(), static_cast<int>(wstr.size()), utf8.data(), needed, nullptr, nullptr);
		return utf8;
	}

	inline std::filesystem::path Utf8Path(std::string_view utf8)
	{
		return std::filesystem::path(Utf8ToWide(utf8));
	}

	inline std::string PathToUtf8(const std::filesystem::path& p)
	{
		return WideToUtf8(p.native());
	}

	inline bool WildcardMatchInsens(std::string_view pattern, std::string_view text)
	{
		size_t p = 0;
		size_t t = 0;
		size_t starIdx = std::string_view::npos;
		size_t matchIdx = 0;

		while (t < text.size()) {
			if (p < pattern.size() && (pattern[p] == '?' ||
					std::tolower(static_cast<unsigned char>(pattern[p])) ==
						std::tolower(static_cast<unsigned char>(text[t])))) {
				++p;
				++t;
			} else if (p < pattern.size() && pattern[p] == '*') {
				starIdx = p++;
				matchIdx = t;
			} else if (starIdx != std::string_view::npos) {
				p = starIdx + 1;
				t = ++matchIdx;
			} else {
				return false;
			}
		}

		while (p < pattern.size() && pattern[p] == '*') {
			++p;
		}
		return p == pattern.size();
	}
}

class wxString
{
public:
	struct Utf8Buffer
	{
		std::string value;
		const char* data() const noexcept { return value.c_str(); }
		const char* c_str() const noexcept { return value.c_str(); }
		operator std::string() const { return value; }
		operator std::string_view() const noexcept { return value; }
	};

	wxString() = default;
	wxString(const char* s) : str(s ? s : "") {}
	wxString(std::string s) : str(std::move(s)) {}
	wxString(std::string_view sv) : str(sv) {}

	static wxString FromUTF8(const char* s) { return wxString(s ? s : ""); }
	static wxString FromUTF8(const std::string& s) { return wxString(s); }
	static wxString FromUTF8(std::string_view s) { return wxString(s); }

	Utf8Buffer ToUTF8() const { return Utf8Buffer{ str }; }
	const std::string& ToStdString() const noexcept { return str; }
	const char* c_str() const noexcept { return str.c_str(); }
	operator const std::string&() const noexcept { return str; }
	bool empty() const noexcept { return str.empty(); }
	bool IsEmpty() const noexcept { return str.empty(); }

	int CmpNoCase(const wxString& other) const noexcept
	{
		size_t n = std::min(str.size(), other.str.size());
		for (size_t i = 0; i < n; ++i) {
			unsigned char a = static_cast<unsigned char>(std::tolower(static_cast<unsigned char>(str[i])));
			unsigned char b = static_cast<unsigned char>(std::tolower(static_cast<unsigned char>(other.str[i])));
			if (a != b) {
				return a < b ? -1 : 1;
			}
		}
		if (str.size() == other.str.size()) {
			return 0;
		}
		return str.size() < other.str.size() ? -1 : 1;
	}

	friend bool operator==(const wxString& a, const wxString& b) noexcept { return a.str == b.str; }
	friend bool operator!=(const wxString& a, const wxString& b) noexcept { return a.str != b.str; }
	friend wxString operator+(const wxString& a, const char* b) { return wxString(a.str + (b ? b : "")); }
	friend wxString operator+(const char* a, const wxString& b) { return wxString(std::string(a ? a : "") + b.str); }
	friend wxString operator+(const wxString& a, const wxString& b) { return wxString(a.str + b.str); }

	template <typename... Args>
	static wxString Format(const char* fmt, Args&&... args)
	{
		return FormatImpl(fmt, FormatArg(std::forward<Args>(args))...);
	}

private:
	template <typename T>
	static decltype(auto) FormatArg(const T& val) noexcept
	{
		if constexpr (std::is_same_v<std::decay_t<T>, wxString> || std::is_same_v<std::decay_t<T>, std::string>) {
			return val.c_str();
		} else {
			return val;
		}
	}

	static wxString FormatImpl(const char* fmt, ...)
	{
		va_list ap;
		va_start(ap, fmt);
		va_list ap2;
		va_copy(ap2, ap);
		int needed = std::vsnprintf(nullptr, 0, fmt, ap);
		va_end(ap);
		if (needed <= 0) {
			va_end(ap2);
			return {};
		}
		std::string out(static_cast<size_t>(needed), '\0');
		std::vsnprintf(out.data(), out.size() + 1, fmt, ap2);
		va_end(ap2);
		return wxString(std::move(out));
	}

	std::string str;
};

using wxArrayString = std::vector<wxString>;

class wxDir
{
public:
	static bool Exists(const wxString& dir)
	{
		std::error_code ec;
		return std::filesystem::is_directory(autoslide_wx::Utf8Path(dir.ToStdString()), ec);
	}

	static size_t GetAllFiles(const wxString& dirname, wxArrayString* files, const wxString& filespec = "")
	{
		if (!files) {
			return 0;
		}
		const size_t startCount = files->size();
		std::error_code ec;
		const auto root = autoslide_wx::Utf8Path(dirname.ToStdString());
		if (!std::filesystem::is_directory(root, ec)) {
			return 0;
		}

		const std::string spec = filespec.ToStdString();
		std::vector<std::string> found;

		std::filesystem::recursive_directory_iterator it(
			root, std::filesystem::directory_options::skip_permission_denied, ec);
		std::filesystem::recursive_directory_iterator end;
		while (!ec && it != end) {
			if (it->is_regular_file(ec)) {
				std::string full = autoslide_wx::PathToUtf8(it->path());
				std::string fname = autoslide_wx::PathToUtf8(it->path().filename());
				if (spec.empty() || autoslide_wx::WildcardMatchInsens(spec, fname)) {
					found.push_back(std::move(full));
				}
			}
			it.increment(ec);
		}

		std::sort(found.begin(), found.end(), [](const std::string& a, const std::string& b) {
			const size_t n = std::min(a.size(), b.size());
			for (size_t i = 0; i < n; ++i) {
				unsigned char ca = static_cast<unsigned char>(std::tolower(static_cast<unsigned char>(a[i])));
				unsigned char cb = static_cast<unsigned char>(std::tolower(static_cast<unsigned char>(b[i])));
				if (ca != cb) {
					return ca < cb;
				}
			}
			return a.size() < b.size();
		});

		for (auto& f : found) {
			files->emplace_back(std::move(f));
		}
		return files->size() - startCount;
	}
};

enum
{
	wxPATH_NORM_DOTS = 1,
	wxPATH_NORM_ABSOLUTE = 2,
	wxPATH_GET_VOLUME = 1,
	wxPATH_GET_SEPARATOR = 2
};

class wxFileName
{
public:
	static wxFileName DirName(const wxString& dir)
	{
		wxFileName fn;
		fn.path_ = autoslide_wx::Utf8Path(dir.ToStdString());
		return fn;
	}

	bool Normalize(int)
	{
		std::error_code ec;
		auto absPath = std::filesystem::absolute(path_, ec);
		if (!ec) {
			path_ = absPath.lexically_normal();
			return true;
		}
		path_ = path_.lexically_normal();
		return true;
	}

	wxString GetPath(int flags = 0) const
	{
		std::string s = autoslide_wx::PathToUtf8(path_);
		if ((flags & wxPATH_GET_SEPARATOR) != 0 && !s.empty() && s.back() != '\\' && s.back() != '/') {
			s.push_back('\\');
		}
		return wxString(std::move(s));
	}

private:
	std::filesystem::path path_;
};

class wxStringTokenizer
{
public:
	wxStringTokenizer(const wxString& str, const char* delims)
		: source_(str.ToStdString()), delims_(delims ? delims : "")
	{
		Advance();
	}

	bool HasMoreTokens() const noexcept { return hasToken_; }

	wxString GetNextToken()
	{
		wxString out(current_);
		Advance();
		return out;
	}

private:
	void Advance()
	{
		hasToken_ = false;
		current_.clear();
		while (pos_ < source_.size()) {
			auto next = source_.find_first_of(delims_, pos_);
			if (next == std::string::npos) {
				current_ = source_.substr(pos_);
				pos_ = source_.size();
				hasToken_ = true;
				return;
			}
			if (next > pos_) {
				current_ = source_.substr(pos_, next - pos_);
				pos_ = next + 1;
				hasToken_ = true;
				return;
			}
			pos_ = next + 1;
		}
	}

	std::string source_;
	std::string delims_;
	size_t pos_ = 0;
	std::string current_;
	bool hasToken_ = false;
};

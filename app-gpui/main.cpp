// The player's executable, which is a few lines of C++ around a Rust library.
//
// That way round, rather than a Rust binary linking C++, because of who knows
// what: the engine, the codecs and the two dozen libraries vcpkg builds for
// them are CMake targets with CMake's idea of a link line, and cargo would have
// to be taught all of it. Linked from here, the interface is one more static
// library on a line CMake was already writing.

extern "C" int xpcog_gpui_main(int argc, const char* const* argv);

#ifdef _WIN32

#include <string>
#include <vector>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

// wmain, not main: main's arguments arrive in the process's ANSI code page,
// and a file whose name has a character outside it arrives as question marks
// -- which is then a file that does not exist. Everything below this speaks
// UTF-8, so the conversion happens once, here.
int wmain(int argc, wchar_t** wide) {
    std::vector<std::string> arguments;
    arguments.reserve(static_cast<std::size_t>(argc));
    for (int index = 0; index < argc; ++index) {
        const int length =
            WideCharToMultiByte(CP_UTF8, 0, wide[index], -1, nullptr, 0, nullptr, nullptr);
        std::string text(static_cast<std::size_t>(length > 0 ? length - 1 : 0), '\0');
        if (length > 1) {
            WideCharToMultiByte(CP_UTF8, 0, wide[index], -1, text.data(), length, nullptr, nullptr);
        }
        arguments.push_back(std::move(text));
    }
    std::vector<const char*> pointers;
    pointers.reserve(arguments.size());
    for (const std::string& argument : arguments) {
        pointers.push_back(argument.c_str());
    }
    return xpcog_gpui_main(argc, pointers.data());
}

#else

int main(int argc, char** argv) { return xpcog_gpui_main(argc, argv); }

#endif
